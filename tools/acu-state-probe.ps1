# Que hace el motor en el menu de pausa y en la vista de aguila, leido del log del plugin.
# Separa el log en ventanas (juego / pausa / aguila) para ver si el juego sigue redibujando la escena
# y si el jitter que recibe FSR se aplico de verdad en cada una.
param(
    [int]$HoldSeconds = 14,
    [string]$Spot = '1200.23 150.99 39.00'
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$log = Join-Path $plugins 'ACUUpscale.log'

function Get-LogCount { if (Test-Path $log) { @(Get-Content $log).Count } else { 0 } }
function Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k -GapMs 120 | Out-Null }

function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
}

# De cada linea de estadisticas saca solo lo que distingue un estado de otro.
function Summarize([string[]]$lines, [string]$label) {
    $stats = @($lines | Where-Object { $_ -match 'jittered scene passes' })
    "--- $label ($($stats.Count) muestras de 30 cuadros)"
    if (-not $stats) { '    (el plugin no escribio estadisticas en esta ventana)'; return }
    foreach ($s in ($stats | Select-Object -Last 3)) {
        $passes = if ($s -match 'jittered scene passes in the last \d+ frames: (\d+)') { $Matches[1] } else { '?' }
        $lag = if ($s -match 'executed jitter lag 0/1/2/3/none: ([\d/]+)') { $Matches[1] } else { '?' }
        $scene = if ($s -match 'jittered \{([^}]*)\}') { $Matches[1] } else { '?' }
        "    pases jittereados $passes | lag $lag | uploads $scene"
    }
    $others = @($lines | Where-Object { $_ -notmatch 'jittered scene passes' -and $_ -notmatch 'scene:' -and $_.Trim() })
    foreach ($o in ($others | Select-Object -Last 6)) { "    $($o.Substring(0, [Math]::Min(190, $o.Length)))" }
}

if (-not (Get-Process ACU -ErrorAction SilentlyContinue)) { 'el juego no esta abierto'; exit 1 }
Send-Scene @("teleport $Spot") 8

$m0 = Get-LogCount
Start-Sleep -Seconds $HoldSeconds
$m1 = Get-LogCount
Keys 'ESC'; Start-Sleep -Seconds 2
$m2 = Get-LogCount
Start-Sleep -Seconds $HoldSeconds
$m3 = Get-LogCount
Keys 'ESC'; Start-Sleep -Seconds 3
Send-Scene @("teleport $Spot") 6
$m4 = Get-LogCount
Keys 'V'; Start-Sleep -Seconds 2
$m5 = Get-LogCount
Start-Sleep -Seconds $HoldSeconds
$m6 = Get-LogCount
Keys 'V'; Start-Sleep -Seconds 2

$all = @(Get-Content $log)
Summarize $all[$m0..([Math]::Max($m0, $m1 - 1))] 'JUEGO normal'
Summarize $all[$m2..([Math]::Max($m2, $m3 - 1))] 'MENU DE PAUSA'
Summarize $all[$m5..([Math]::Max($m5, $m6 - 1))] 'VISTA DE AGUILA'
"(lineas del log: juego $m0-$m1, pausa $m2-$m3, aguila $m5-$m6)"
