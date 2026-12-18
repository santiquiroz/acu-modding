# El menu de pausa por configuracion: como se dibuja y a cuantos fps.
# Parte de estar en partida (lo comprueba con `pos`) para no capturar un menu que ya estaba abierto.
param(
    [string]$Configs = 'on jitter framegen hudless nr nr_small nr_reuse=6;on jitter hudless;off',
    [string]$OutDir = (Join-Path $env:TEMP "acu-pausa-$(Get-Date -Format 'HHmmss')"),
    [int]$SettleSeconds = 5
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$log = Join-Path $plugins 'ACUUpscale.log'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$acu = Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $acu) { 'el juego no esta abierto'; exit 1 }
$hwnd = $acu.MainWindowHandle.ToInt64()

function Get-LogCount { if (Test-Path $log) { @(Get-Content $log).Count } else { 0 } }
function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    $skip = Get-LogCount
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
    @(Get-Content $log | Select-Object -Skip $skip | Where-Object { $_ -match 'scene:' })
}
function In-Game {
    $line = @(Send-Scene @('pos') 1) | Where-Object { $_ -match 'scene: pos' } | Select-Object -Last 1
    # En el menu principal y durante la carga la posicion sale 0 0 0: eso no es estar en partida.
    if ($line -match 'pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)') {
        return (([double]$Matches[1] -ne 0) -or ([double]$Matches[2] -ne 0) -or ([double]$Matches[3] -ne 0))
    }
    $false
}
function Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k -GapMs 120 | Out-Null }
function Snap([string]$n) { & $py -I "$tools\wgc-snap.py" $hwnd (Join-Path $OutDir "$n.png") 2>&1 | Out-Null }

# Cualquier menu que haya quedado abierto falsea la medida: se cierra antes de empezar.
for ($i = 0; $i -lt 4 -and -not (In-Game); $i++) { Keys 'ESC'; Start-Sleep -Seconds 2 }
if (-not (In-Game)) { 'no se pudo volver a la partida'; exit 2 }
'en partida'

$n = 0
foreach ($cfg in ($Configs -split ';' | ForEach-Object Trim | Where-Object { $_ })) {
    $n++
    $slug = 'p{0:D2}' -f $n
    Set-Content -Path $fsrCfg -Value $cfg -Encoding ASCII -NoNewline
    Start-Sleep -Seconds $SettleSeconds
    Snap "$slug-juego"
    Keys 'ESC'; Start-Sleep -Seconds 4
    Snap "$slug-pausa-1"; Start-Sleep -Milliseconds 700; Snap "$slug-pausa-2"
    Keys 'ESC'; Start-Sleep -Seconds 3
    $back = In-Game
    "$slug : $cfg  (volvio a partida: $back)"
}
Set-Content -Path $fsrCfg -Value 'on jitter framegen hudless nr nr_small nr_reuse=6' -Encoding ASCII -NoNewline
"capturas en $OutDir"
