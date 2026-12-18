# Compara lo que el juego deja en el back buffer (captura de ReShade, F13) con lo que acaba en pantalla
# (captura WGC), con y sin el camino de presentacion D3D12.
# Si el back buffer sale igual en los dos y la pantalla no, el ruido lo pone la presentacion.
param(
    [string]$ConfigA = 'on jitter framegen hudless nr nr_small nr_reuse=6',
    [string]$ConfigB = 'on jitter hudless nr nr_small nr_reuse=6',
    [string]$NameA = 'conD3D12',
    [string]$NameB = 'sinD3D12',
    [int]$SettleSeconds = 6,
    [string]$OutDir = (Join-Path $env:TEMP "acu-bb-$(Get-Date -Format 'HHmmss')")
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$game = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity"
$plugins = "$game\ACUFixes\plugins"
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Get-Acu { Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1 }
if (-not (Get-Acu)) { 'el juego no esta abierto'; exit 1 }
function Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k -GapMs 150 | Out-Null }

# ReShade guarda donde diga SavePath de su ini, no junto al ejecutable; se localiza por fecha.
$shotDir = $game
$savePath = (Select-String -Path "$game\ReShade.ini" -Pattern '^SavePath=(.+)$' | Select-Object -First 1)
if ($savePath) { $shotDir = $savePath.Matches[0].Groups[1].Value.Trim() }
"capturas de ReShade en: $shotDir"
function Newest-Shot([datetime]$after) {
    Get-ChildItem $shotDir -Filter '*.png' -ErrorAction SilentlyContinue |
        Where-Object { $_.LastWriteTime -gt $after } | Sort-Object LastWriteTime -Descending | Select-Object -First 1
}

foreach ($v in @(@{ n = $NameA; c = $ConfigA }, @{ n = $NameB; c = $ConfigB })) {
    Set-Content -Path $fsrCfg -Value $v.c -Encoding ASCII -NoNewline
    Start-Sleep -Seconds $SettleSeconds
    $before = Get-Date
    Keys 'F13'
    Start-Sleep -Seconds 3
    $shot = Newest-Shot $before
    if ($shot) {
        Move-Item $shot.FullName (Join-Path $OutDir "$($v.n)-backbuffer-1.png") -Force
    }
    else {
        "    AVISO: ReShade no guardo captura para $($v.n)"
    }
    & $py -I "$tools\wgc-snap.py" ((Get-Acu).MainWindowHandle.ToInt64()) (Join-Path $OutDir "$($v.n)-pantalla-1.png") 2>&1 | Out-Null
    "$($v.n) listo"
}
Set-Content -Path $fsrCfg -Value $ConfigA -Encoding ASCII -NoNewline
"capturas en $OutDir"
