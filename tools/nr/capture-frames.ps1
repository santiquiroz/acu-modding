# Capture gameplay frames for NR training, unattended (idle PC only).
param(
    [int]$Count = 400,
    [int]$MinIdleSeconds = 180,
    [string]$OutDir = "$env:LOCALAPPDATA\acu-modding\nr\train\frames-game-$(Get-Date -Format yyyyMMdd-HHmmss)"
)
$ErrorActionPreference = 'Stop'
# $PSScriptRoot here is tools\nr; the game scripts live in tools.
$tools = Split-Path $PSScriptRoot -Parent
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$ollamaToggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class CapIdle {
    [StructLayout(LayoutKind.Sequential)] struct LASTINPUTINFO { public uint cbSize; public uint dwTime; }
    [StructLayout(LayoutKind.Sequential)] struct RECT { public int Left; public int Top; public int Right; public int Bottom; }
    [StructLayout(LayoutKind.Sequential)] struct MONITORINFO { public uint cbSize; public RECT rcMonitor; public RECT rcWork; public uint dwFlags; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LASTINPUTINFO i);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr h, out RECT r);
    [DllImport("user32.dll")] static extern IntPtr MonitorFromWindow(IntPtr h, uint f);
    [DllImport("user32.dll")] static extern bool GetMonitorInfo(IntPtr h, ref MONITORINFO m);
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr h, out uint p);
    public static uint IdleMs() {
        LASTINPUTINFO i = new LASTINPUTINFO();
        i.cbSize = (uint)Marshal.SizeOf(i);
        if (!GetLastInputInfo(ref i)) return 0;
        return unchecked((uint)Environment.TickCount - i.dwTime);
    }
    public static bool FgCoversMonitor(out uint pid) {
        pid = 0;
        IntPtr fg = GetForegroundWindow();
        if (fg == IntPtr.Zero) return false;
        RECT r;
        if (!GetWindowRect(fg, out r)) return false;
        MONITORINFO mi = new MONITORINFO();
        mi.cbSize = (uint)Marshal.SizeOf(mi);
        if (!GetMonitorInfo(MonitorFromWindow(fg, 2), ref mi)) return false;
        GetWindowThreadProcessId(fg, out pid);
        return r.Left <= mi.rcMonitor.Left && r.Top <= mi.rcMonitor.Top
            && r.Right >= mi.rcMonitor.Right && r.Bottom >= mi.rcMonitor.Bottom;
    }
}
"@

function Stop-Acu {
    $p = Get-Process ACU -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return }
    [void]$p.CloseMainWindow()
    if (-not $p.WaitForExit(30000)) { Stop-Process -Id $p.Id -Force; [void]$p.WaitForExit(10000) }
    Start-Sleep -Seconds 4
}

function Start-AcuInGame {
    for ($try = 1; $try -le 3; $try++) {
        & pwsh -NoProfile -File "$tools\acu-run.ps1" -SpamSeconds 75 -SpamKey 'ENTER,SPACE' -OutDir "$OutDir\launch$try" | Select-Object -Last 1
        if ($LASTEXITCODE -eq 0) { return $true }
        Stop-Acu
    }
    $false
}

function Test-ForegroundFullscreen {
    $fgPid = [uint32]0
    if (-not [CapIdle]::FgCoversMonitor([ref]$fgPid)) { return $false }
    $proc = Get-Process -Id $fgPid -ErrorAction SilentlyContinue
    -not ($proc -and $proc.ProcessName -eq 'ACU')
}

function Get-RandomKeys([Random]$r) {
    $keys = 'PAN{0}*{1}' -f $r.Next(-1500, 1501), $r.Next(300, 1501)
    $roll = $r.NextDouble()
    if ($roll -lt 0.50) { $keys += ',W*{0}' -f $r.Next(500, 3501) }
    # back and strafe unstick the character from walls (the first capture stalled in one roof corner)
    elseif ($roll -lt 0.65) { $keys += ',S*{0}' -f $r.Next(500, 2001) }
    elseif ($roll -lt 0.80) { $keys += ',{0}*{1}' -f ('A', 'D')[$r.Next(2)], $r.Next(400, 1501) }
    elseif ($roll -lt 0.90) { $keys += ',SPACE' }
    $keys
}

function Get-DumpSize([string]$Log) {
    $line = Select-String -Path $Log -Pattern 'upscale frame dump 0: (\d+)x(\d+)' -ErrorAction SilentlyContinue | Select-Object -Last 1
    if (-not $line) { return $null }
    @([int]$line.Matches[0].Groups[1].Value, [int]$line.Matches[0].Groups[2].Value)
}

if ([CapIdle]::IdleMs() -lt ($MinIdleSeconds * 1000) -or (Test-ForegroundFullscreen)) { 'capture: user active'; exit 3 }

$fsrFile = Join-Path $plugins 'ACUUpscale-fsr.txt'
$fsrExisted = Test-Path $fsrFile
$fsrSaved = if ($fsrExisted) { [IO.File]::ReadAllBytes($fsrFile) } else { $null }
Set-Content -Path $fsrFile -Value 'on jitter' -NoNewline
# The user may have paused Ollama on purpose; only bring it back if this run stopped it.
$ollamaWasRunning = [bool](Get-Process -Name 'ollama', 'ollama app' -ErrorAction SilentlyContinue)
$saved = 0
try {
    & $ollamaToggle pause
    # acu-run's ENTER/SPACE spam is meant for the title screens; on a running game it lands in gameplay menus.
    Stop-Acu
    if (-not (Start-AcuInGame)) { 'NO_GAMEPLAY'; exit 2 }
    New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
    $rand = [Random]::new()
    $logFile = Join-Path $plugins 'ACUUpscale.log'
    $dumpFlag = Join-Path $plugins 'ACUUpscale-dumpframe.txt'
    for ($i = 0; $i -lt $Count; $i++) {
        $keyOut = & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys (Get-RandomKeys $rand) 2>&1 | Out-String
        if ($keyOut -match 'not in the foreground') { break }
        Start-Sleep -Milliseconds 1500
        if ([CapIdle]::IdleMs() -lt 1200) { 'capture: user input, stopping'; break }
        Remove-Item (Join-Path $plugins 'ACUUpscale-frame-*.raw') -ErrorAction SilentlyContinue
        Set-Content -Path $dumpFlag -Value '' -NoNewline
        $raw = Join-Path $plugins 'ACUUpscale-frame-in0.raw'
        $deadline = (Get-Date).AddSeconds(10)
        while ((-not (Test-Path $raw)) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
        $w = 0; $h = 0
        if (Test-Path $raw) {
            $size = Get-DumpSize $logFile
            if ($size) { $w, $h = $size }
        }
        $want = [long]$w * $h * 4
        while ($w -gt 0 -and (Test-Path $raw) -and (Get-Item $raw).Length -lt $want -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
        if ($w -gt 0 -and (Test-Path $raw) -and (Get-Item $raw).Length -ge $want) {
            $png = Join-Path $OutDir ('game_{0:0000}.png' -f $saved)
            & $py -I "$tools\nr\dump_to_frame.py" $raw $w $h $png --min-mean 25 --min-std 20
            if ($LASTEXITCODE -eq 0) { $saved++ }
        }
        Remove-Item (Join-Path $plugins 'ACUUpscale-frame-*.raw') -ErrorAction SilentlyContinue
    }
    "capture: $saved frames in $OutDir"
    if ($saved -gt 0) { exit 0 } else { exit 1 }
}
finally {
    Stop-Acu
    if ($fsrExisted) { [IO.File]::WriteAllBytes($fsrFile, $fsrSaved) } else { Remove-Item $fsrFile -ErrorAction SilentlyContinue }
    try {
        if ($ollamaWasRunning) { & $ollamaToggle resume }
    }
    catch {
        Write-Output "WARN: no se pudo reanudar Ollama: $($_.Exception.Message)"
    }
    Remove-Item (Join-Path $plugins 'ACUUpscale-dumpframe.txt') -ErrorAction SilentlyContinue
}
