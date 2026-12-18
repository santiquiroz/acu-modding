# Vista de aguila en un interior con paredes, con y sin el camino de presentacion D3D12.
# Interior porque el sintoma reportado es ver objetos a traves de paredes, que a cielo abierto no se aprecia.
param(
    [string]$ConfigA = 'on jitter framegen hudless nr nr_small nr_reuse=6',
    [string]$ConfigB = 'on jitter hudless nr nr_small nr_reuse=6',
    [string]$NameA = 'fg',
    [string]$NameB = 'nofg',
    [string]$Spot = '601.65 -33.33 19.37',
    [int]$SettleSeconds = 5,
    [string]$OutDir = (Join-Path $env:TEMP "acu-eagle-$(Get-Date -Format 'HHmmss')")
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$acu = Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
if (-not $acu) { 'el juego no esta abierto'; exit 1 }
$hwnd = $acu.MainWindowHandle.ToInt64()

function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
}
function Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k -GapMs 120 | Out-Null }
function Snap([string]$n) { & $py -I "$tools\wgc-snap.py" $hwnd (Join-Path $OutDir "$n.png") 2>&1 | Out-Null }

Send-Scene @('weather clear') 5
Send-Scene @("teleport $Spot") 10

foreach ($v in @(@{ n = $NameA; c = $ConfigA }, @{ n = $NameB; c = $ConfigB })) {
    Set-Content -Path $fsrCfg -Value $v.c -Encoding ASCII -NoNewline
    Start-Sleep -Seconds $SettleSeconds
    Snap "$($v.n)-normal-1"; Start-Sleep -Milliseconds 500; Snap "$($v.n)-normal-2"
    Keys 'V'; Start-Sleep -Milliseconds 2000
    Snap "$($v.n)-aguila-1"; Start-Sleep -Milliseconds 500; Snap "$($v.n)-aguila-2"
    Keys 'V'; Start-Sleep -Milliseconds 1200
    "$($v.n) listo"
}
Set-Content -Path $fsrCfg -Value $ConfigA -Encoding ASCII -NoNewline
"capturas en $OutDir"
