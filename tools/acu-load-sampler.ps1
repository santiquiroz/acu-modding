param(
    [Parameter(Mandatory)][string]$OutCsv,
    [int]$IntervalMs = 250,
    [string]$StopFile = '',
    [double]$MaxMinutes = 60,
    [string]$ProcessName = 'ACU'
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class AcuSamplerNative
{
    [StructLayout(LayoutKind.Sequential)]
    public struct IO_COUNTERS
    {
        public ulong ReadOperationCount;
        public ulong WriteOperationCount;
        public ulong OtherOperationCount;
        public ulong ReadTransferCount;
        public ulong WriteTransferCount;
        public ulong OtherTransferCount;
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    public static extern IntPtr OpenProcess(uint desiredAccess, bool inheritHandle, uint processId);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool GetProcessIoCounters(IntPtr process, out IO_COUNTERS counters);

    [DllImport("kernel32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool CloseHandle(IntPtr handle);
}
'@

$inv = [Globalization.CultureInfo]::InvariantCulture
$header = 'unix_ms,pid,io_read_bytes,io_read_ops,io_other_bytes,cpu_ms,top_thread_pct,busy_threads,ws_mb,private_mb,disk_read_Bps,sys_cpu_pct,gpu_3d_pct,gpu_compute_pct'
$clock = [Diagnostics.Stopwatch]::new()
$io = @{ Pid = 0; Handle = [IntPtr]::Zero }
$threads = @{ Pid = 0; Ms = @{}; At = 0.0 }
$gpu = @{ Pid = 0; Category = $null; Previous = @{} }

function New-Counter([string]$Category, [string]$Counter, [string]$Instance) {
    try {
        $result = [Diagnostics.PerformanceCounter]::new($Category, $Counter, $Instance)
        # Rate counters return 0 on their first read.
        [void]$result.NextValue()
        return $result
    }
    catch { return $null }
}

function Read-Counter($Counter) {
    try { if ($null -ne $Counter) { return [double]$Counter.NextValue() } } catch {}
    return 0.0
}

function Format-Decimal([double]$Value) {
    return $Value.ToString('F1', $inv)
}

function Close-IoHandle {
    if ($io.Handle -ne [IntPtr]::Zero) { [void][AcuSamplerNative]::CloseHandle($io.Handle) }
    $io.Handle = [IntPtr]::Zero
    $io.Pid = 0
}

function Get-IoFields([int]$Id) {
    if ($io.Pid -ne $Id) {
        Close-IoHandle
        $io.Handle = [AcuSamplerNative]::OpenProcess(0x1000, $false, $Id)
        if ($io.Handle -ne [IntPtr]::Zero) { $io.Pid = $Id }
    }
    $counters = [AcuSamplerNative+IO_COUNTERS]::new()
    if ($io.Handle -eq [IntPtr]::Zero -or -not [AcuSamplerNative]::GetProcessIoCounters($io.Handle, [ref]$counters)) {
        return '', '', ''
    }
    return $counters.ReadTransferCount.ToString($inv), $counters.ReadOperationCount.ToString($inv), $counters.OtherTransferCount.ToString($inv)
}

function Get-ThreadFields($Process) {
    if ($threads.Pid -ne $Process.Id) { $threads.Ms = @{} }
    $now = $clock.Elapsed.TotalMilliseconds
    $wall = $now - $threads.At
    $current = @{}
    $top = 0.0
    $busy = 0
    foreach ($thread in $Process.Threads) {
        try {
            $id = $thread.Id
            $ms = $thread.TotalProcessorTime.TotalMilliseconds
            $current[$id] = $ms
            if ($threads.Ms.ContainsKey($id) -and $wall -gt 0) {
                $pct = ($ms - $threads.Ms[$id]) / $wall * 100
                if ($pct -gt $top) { $top = $pct }
                if ($pct -gt 50) { $busy++ }
            }
        }
        catch {}
    }
    $threads.Pid = $Process.Id
    $threads.Ms = $current
    $threads.At = $now
    return (Format-Decimal $top), $busy.ToString($inv)
}

# One category read per tick: NextValue on each instance counter re-reads the whole GPU Engine category, which is too slow for the interval.
function Read-GpuUtilization {
    try {
        if ($null -eq $gpu.Category) { $gpu.Category = [Diagnostics.PerformanceCounterCategory]::new('GPU Engine') }
        foreach ($collection in $gpu.Category.ReadCategory().Values) {
            if ($collection.CounterName -eq 'Utilization Percentage') { return $collection.Values }
        }
    }
    catch {}
    return @()
}

function Get-GpuFields([int]$Id) {
    if ($gpu.Pid -ne $Id) { $gpu.Previous = @{} }
    $current = @{}
    $sum3d = 0.0
    $sumCompute = 0.0
    foreach ($instance in Read-GpuUtilization) {
        try {
            $name = $instance.InstanceName
            if ($name -notlike "*pid_${Id}_*") { continue }
            $current[$name] = $instance.Sample
            if (-not $gpu.Previous.ContainsKey($name)) { continue }
            $value = [Diagnostics.CounterSample]::Calculate($gpu.Previous[$name], $current[$name])
            if ($name -like '*engtype_3D*') { $sum3d += $value }
            if ($name -like '*engtype_Compute*') { $sumCompute += $value }
        }
        catch {}
    }
    $gpu.Pid = $Id
    $gpu.Previous = $current
    return (Format-Decimal $sum3d), (Format-Decimal $sumCompute)
}

function Get-ProcessSample {
    $found = @()
    try {
        $found = [Diagnostics.Process]::GetProcessesByName($ProcessName)
        if ($found.Count -eq 0) {
            Close-IoHandle
            return $null
        }
        $process = $found[0]
        $ioFields = Get-IoFields $process.Id
        $cpu = Format-Decimal $process.TotalProcessorTime.TotalMilliseconds
        $threadFields = Get-ThreadFields $process
        $memory = @($process.WorkingSet64, $process.PrivateMemorySize64) | ForEach-Object { [long][Math]::Floor($_ / 1MB) }
        return @{
            Pid = $process.Id
            Fields = @($ioFields) + $cpu + @($threadFields) + @($memory)
            Gpu = Get-GpuFields $process.Id
        }
    }
    catch {
        Close-IoHandle
        return $null
    }
    finally {
        foreach ($candidate in $found) { $candidate.Dispose() }
    }
}

function Get-SampleLine {
    $unixMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    $disk = ([long](Read-Counter $diskCounter)).ToString($inv)
    $cpu = Format-Decimal (Read-Counter $sysCounter)
    $sample = Get-ProcessSample
    if ($null -eq $sample) {
        $fields = @($unixMs, 0) + @('') * 8 + @($disk, $cpu, '', '')
    }
    else {
        $fields = @($unixMs, $sample.Pid) + $sample.Fields + @($disk, $cpu) + @($sample.Gpu)
    }
    return $fields -join ','
}

# .NET resolves relative paths against the process directory, not the PowerShell location.
$OutCsv = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutCsv)
if ($StopFile) { $StopFile = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($StopFile) }

$diskCounter = New-Counter 'PhysicalDisk' 'Disk Read Bytes/sec' '_Total'
$sysCounter = New-Counter 'Processor Information' '% Processor Utility' '_Total'
if ($null -eq $sysCounter) { $sysCounter = New-Counter 'Processor' '% Processor Time' '_Total' }
# The first category read loads the counter metadata and must not eat into the schedule.
$null = Read-GpuUtilization

$writer = [IO.StreamWriter]::new($OutCsv, $false, [Text.UTF8Encoding]::new($false))
$samples = 0
try {
    $writer.AutoFlush = $true
    $writer.WriteLine($header)
    Write-Host "sampler: $ProcessName every $IntervalMs ms -> $OutCsv"
    $clock.Start()
    for ($n = 0; $clock.Elapsed.TotalMinutes -lt $MaxMinutes; $n++) {
        $delay = [double]$n * $IntervalMs - $clock.Elapsed.TotalMilliseconds
        if ($delay -gt 0) { Start-Sleep -Milliseconds ([int][Math]::Ceiling($delay)) }
        if ($clock.Elapsed.TotalMinutes -ge $MaxMinutes) { break }
        if ($StopFile -and (Test-Path -LiteralPath $StopFile)) { break }
        try {
            $writer.WriteLine((Get-SampleLine))
            $samples++
        }
        catch {}
    }
}
finally {
    Close-IoHandle
    foreach ($counter in @($diskCounter, $sysCounter)) { if ($null -ne $counter) { $counter.Dispose() } }
    $writer.Dispose()
}

Write-Host "sampler: $samples samples -> $OutCsv"
