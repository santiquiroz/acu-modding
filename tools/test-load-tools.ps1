$ErrorActionPreference = 'Stop'

$header = 'unix_ms,pid,io_read_bytes,io_read_ops,io_other_bytes,cpu_ms,top_thread_pct,busy_threads,ws_mb,private_mb,disk_read_Bps,sys_cpu_pct,gpu_3d_pct,gpu_compute_pct'
$tempRoot = [IO.Path]::GetTempPath()
$csv = Join-Path $tempRoot ("acu-load-sampler-{0}.csv" -f [Guid]::NewGuid())
$stop = Join-Path $tempRoot ("acu-load-stop-{0}.txt" -f [Guid]::NewGuid())
$stopCsv = Join-Path $tempRoot ("acu-load-stop-{0}.csv" -f [Guid]::NewGuid())

try {
    $completed = $false
    & pwsh -NoProfile -File "$PSScriptRoot/acu-load-sampler.ps1" -OutCsv $csv -ProcessName explorer -MaxMinutes 0.06
    if ($LASTEXITCODE -ne 0) { throw "Sampler process exited with code $LASTEXITCODE" }

    $lines = [IO.File]::ReadAllLines($csv)
    if ($lines.Count -eq 0 -or $lines[0] -ne $header) { throw 'Header does not equal the exact required header' }
    if ($lines.Count -lt 9) { throw "Expected at least 8 data rows, found $($lines.Count - 1)" }

    $rows = @()
    foreach ($line in $lines | Select-Object -Skip 1) {
        $fields = $line.Split(',')
        if ($fields.Count -ne 14) { throw "Expected 14 fields in every row, found $($fields.Count)" }
        $rows += ,$fields
    }

    $lastPid = [int64]0
    if (-not [int64]::TryParse($rows[-1][1], [ref]$lastPid) -or $lastPid -le 0) {
        throw 'Last row pid is not greater than 0'
    }

    $previousRead = @{}
    foreach ($fields in $rows) {
        $rowPid = [int64]$fields[1]
        if ($rowPid -eq 0) { continue }
        [uint64]$readBytes = 0
        if (-not [uint64]::TryParse($fields[2], [Globalization.NumberStyles]::Integer, [Globalization.CultureInfo]::InvariantCulture, [ref]$readBytes)) {
            throw "io_read_bytes is not numeric: $($fields[2])"
        }
        if ($previousRead.ContainsKey([string]$rowPid) -and $readBytes -lt $previousRead[[string]$rowPid]) {
            throw 'io_read_bytes decreased within the same pid'
        }
        $previousRead[[string]$rowPid] = $readBytes

        [double]$diskValue = 0
        [double]$sysValue = 0
        if (-not [double]::TryParse($fields[10], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$diskValue)) {
            throw "disk_read_Bps is not numeric: $($fields[10])"
        }
        if (-not [double]::TryParse($fields[11], [Globalization.NumberStyles]::Float, [Globalization.CultureInfo]::InvariantCulture, [ref]$sysValue)) {
            throw "sys_cpu_pct is not numeric: $($fields[11])"
        }
    }

    # A new console window adds seconds of startup that would count against the exit timeout.
    $proc = Start-Process -FilePath pwsh -ArgumentList @(
        '-NoProfile',
        '-File',
        "`"$PSScriptRoot/acu-load-sampler.ps1`"",
        '-OutCsv',
        "`"$stopCsv`"",
        '-StopFile',
        "`"$stop`"",
        '-MaxMinutes',
        '5'
    ) -PassThru -NoNewWindow

    # The sampler checks StopFile from its loop, which starts after ~6 s of counter setup (header written).
    $deadline = (Get-Date).AddSeconds(30)
    while (-not ([IO.File]::Exists($stopCsv) -and (Get-Item $stopCsv).Length -gt 0) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds 1
    [IO.File]::WriteAllText($stop, 'stop')
    if (-not $proc.WaitForExit(5000)) {
        $proc.Kill()
        throw 'Sampler did not exit within 5000 ms after StopFile appeared'
    }

    $completed = $true
    Write-Host 'test-load-tools: OK'
    exit 0
}
finally {
    foreach ($path in @($csv, $stop, $stopCsv)) {
        if ([IO.File]::Exists($path)) { [IO.File]::Delete($path) }
    }
}
