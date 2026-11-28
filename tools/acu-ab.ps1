param(
    [string[]]$Steps = @('0-base:F14', '1-ssr:F15', '2-nglight:F16', '3-yassgi:F17', '4-radiant:F18', '5-rcao:F19', '6-atmos:F20', '7-photo:F21', '0-base-again:F14'),
    [int]$SettleSeconds = 30,
    [int]$SampleSeconds = 8,
    [string]$ShotDir = 'C:\personal\acu-modding\screenshots',
    [string]$OutCsv
)
$ErrorActionPreference = 'Stop'
$Steps = @($Steps | ForEach-Object { $_ -split ',' })  # pwsh -File passes a comma list as one string
$S = $PSScriptRoot
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'

function Get-Acu {
    Get-Process ACU -ErrorAction Stop | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
}

function Measure-GpuPercent([int]$ProcessId, [int]$Seconds) {
    $samples = Get-Counter "\GPU Engine(pid_${ProcessId}_*engtype_3D)\Utilization Percentage" -SampleInterval 1 -MaxSamples $Seconds
    $perSecond = $samples | ForEach-Object { ($_.CounterSamples | Measure-Object CookedValue -Sum).Sum }
    [math]::Round(($perSecond | Measure-Object -Average).Average, 1)
}

function Save-Screenshot {
    $before = Get-Date
    & "$S/acu-keys.ps1" -Keys 'F13' -GapMs 2500
    Get-ChildItem $ShotDir -File | Where-Object LastWriteTime -gt $before | Sort-Object LastWriteTime | ForEach-Object Name
}

$rows = foreach ($step in $Steps) {
    $name, $key = $step -split ':'
    $acu = Get-Acu
    & "$S/acu-keys.ps1" -Keys $key
    Start-Sleep -Seconds $SettleSeconds
    $gpu = Measure-GpuPercent $acu.Id $SampleSeconds
    $fps = & $py -I "$S/wgc-fps.py" ($acu.MainWindowHandle.ToInt64()) $SampleSeconds
    $shots = (Save-Screenshot) -join ';'
    $row = [pscustomobject]@{ Variant = $name; GpuPercent = $gpu; WgcFps = $fps; Shots = $shots }
    "$($row.Variant) gpu=$($row.GpuPercent)% wgcfps=$($row.WgcFps) shots=$($row.Shots)" | Out-Host
    $row
}
if ($OutCsv) { $rows | Export-Csv -NoTypeInformation -Path $OutCsv }
