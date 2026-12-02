# Screenshots of the current graphics setup on a roof and inside Notre-Dame's nave gallery (day/night/rain, ReShade on/off via Scroll Lock, fps per scenario).
# Teleports the player and changes time and weather, restoring position, the original time of day and free weather at the end.
# Side effect: teleporting into the Notre-Dame gallery can pick up a mission item lying there.
param([string]$OutDir = (Join-Path $env:LOCALAPPDATA "acu-modding\graphics-scenes\$(Get-Date -Format yyyyMMdd-HHmmss)"), [int]$SettleSeconds = 15)
$ErrorActionPreference = 'Stop'
$plugins = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin''s Creed Unity\ACUFixes\plugins'
$tools = $PSScriptRoot
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$fsrFile = Join-Path $plugins 'ACUUpscale-fsr.txt'
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$fpsFile = Join-Path $plugins 'ACUUpscale-fps.txt'
$log = Join-Path $plugins 'ACUUpscale.log'
$bastille = '1200.23 150.99 39.00'
$nave = '601.65 -33.33 19.37'
$seasons = [ordered]@{ morning = '0x7f5f1bb41'; day = '0x7f5f1bc0b'; evening = '0x7f5f1bc07'; night = '0x7f5f1bc03' }

function Stop-Acu {
    $p = Get-Process ACU -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return }
    [void]$p.CloseMainWindow()
    if (-not $p.WaitForExit(30000)) { Stop-Process -Id $p.Id -Force; [void]$p.WaitForExit(10000) }
}

function Get-LogCount { if (Test-Path $log) { @(Get-Content $log).Count } else { 0 } }

function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    $skip = Get-LogCount
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
    @(Get-Content $log | Select-Object -Skip $skip | Where-Object { $_ -match 'scene:' }) | ForEach-Object { "  $_" }
}

function Get-Pos {
    $line = @(Send-Scene @('pos') 1) | Where-Object { $_ -match 'scene: pos' } | Select-Object -Last 1
    if ($line -match 'pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) season (\S+)') {
        return [pscustomobject]@{ X = [double]$Matches[1]; Y = [double]$Matches[2]; Z = [double]$Matches[3]; Season = $Matches[4] }
    }
    $null
}

function Save-Snap([string]$Name) {
    $p = Get-Process ACU | Select-Object -First 1
    $file = Join-Path $OutDir "$Name.png"
    foreach ($try in 1..3) {
        & $py -I "$tools\wgc-snap.py" ($p.MainWindowHandle.ToInt64()) $file 2>&1 | Out-Null
        if (Test-Path $file) { return "snap $Name" }
        Start-Sleep -Milliseconds 500
    }
    "snap $Name failed"
}

function Read-Fps {
    $before = Get-Date
    while (((Get-Date) - $before).TotalSeconds -lt 6) {
        if ((Test-Path $fpsFile) -and (Get-Item $fpsFile).LastWriteTime -gt $before) { return (Get-Content $fpsFile) -join ' ' }
        Start-Sleep -Milliseconds 300
    }
    'fps n/a'
}

function Save-Scenario([string]$Name) {
    "$Name fps: $(Read-Fps)"
    Save-Snap "$Name-on"
    & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys 'SCROLL' | Out-Null
    Start-Sleep -Seconds 2
    Save-Snap "$Name-off"
    & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys 'SCROLL' | Out-Null
    Start-Sleep -Seconds 2
}


function Set-Season([string]$Name) {
    $tries = 0
    $ok = $false
    $season = ''
    while ($tries -lt 18 -and -not $ok) {
        $tries++
        Send-Scene @("tod $Name") 5 | Out-Null
        $season = (Get-Pos).Season
        $ok = ($season -eq $seasons[$Name])
    }
    "tod $Name -> season $season ok=$ok tries=$tries"
}

function Get-SeasonName([string]$Handle) {
    foreach ($k in $seasons.Keys) { if ($seasons[$k] -eq $Handle) { return $k } }
    $null
}

$saved = if (Test-Path $fsrFile) { [IO.File]::ReadAllBytes($fsrFile) } else { $null }
$userSpec = if ($saved) { [Text.Encoding]::ASCII.GetString($saved) } else { 'on' }
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$start = $null
try {
    & pwsh -NoProfile -File "$tools\acu-upscale-test.ps1" -FinalFsr $userSpec -SettleSeconds $SettleSeconds -OutDir (Join-Path $OutDir 'launch') | Select-Object -Last 1
    if (-not (Get-Process ACU -ErrorAction SilentlyContinue)) { 'graphics-scenes: NO_GAMEPLAY'; exit 2 }
    $start = Get-Pos
    if (-not $start) { 'graphics-scenes: no player position'; exit 3 }
    "start $($start.X) $($start.Y) $($start.Z) season $($start.Season)"
    # Leaving the mission area first makes tod take effect.
    Send-Scene @("teleport $bastille") 10 | Out-Null
    Set-Season 'day'
    Send-Scene @('weather clear') 8 | Out-Null
    Send-Scene @("teleport $($start.X) $($start.Y) $($start.Z)") 8 | Out-Null
    Save-Scenario 'roof-day-clear'
    Set-Season 'night'
    Save-Scenario 'roof-night-clear'
    Send-Scene @('weather heavyrain') 15 | Out-Null
    Save-Scenario 'roof-night-rain'
    Send-Scene @("teleport $nave") 10 | Out-Null
    Save-Scenario 'nave-night-rain'
    Send-Scene @('weather clear') 8 | Out-Null
    Save-Scenario 'nave-night-clear'
    Set-Season 'day'
    Save-Scenario 'nave-day-clear'
}
finally {
    if ($start -and (Get-Process ACU -ErrorAction SilentlyContinue)) {
        Send-Scene @("teleport $($start.X) $($start.Y) $($start.Z)", 'weather free') 6 | Out-Null
        $original = Get-SeasonName $start.Season
        if ($null -ne $original) { Set-Season $original } else { "season $($start.Season) not restored: unknown handle" }
        Start-Sleep -Seconds 3
    }
    Stop-Acu
    Remove-Item $sceneFile -ErrorAction SilentlyContinue
    if ($saved) { [IO.File]::WriteAllBytes($fsrFile, $saved) } else { Remove-Item $fsrFile -ErrorAction SilentlyContinue }
}
"graphics-scenes OUT $OutDir"
