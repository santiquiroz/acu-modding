# A/B de una sola opcion con la camara quieta: el unico cambio entre capturas es esa opcion,
# asi que el grano se puede comparar sin que la orientacion de la camara contamine la medida.
param(
    [string]$ConfigA = 'on jitter framegen hudless nr nr_small nr_reuse=6',
    [string]$ConfigB = 'on jitter hudless nr nr_small nr_reuse=6',
    [string]$NameA = 'fg',
    [string]$NameB = 'nofg',
    [int]$Cycles = 3,
    [int]$SettleSeconds = 5,
    [string]$OutDir = (Join-Path $env:TEMP "acu-ab-$(Get-Date -Format 'HHmmss')")
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# El juego recrea su ventana al entrar en partida, asi que el handle se resuelve en cada captura.
function Get-Acu { Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1 }
function Get-Hwnd { (Get-Acu).MainWindowHandle.ToInt64() }
if (-not (Get-Acu)) { 'el juego no esta abierto'; exit 1 }

for ($c = 1; $c -le $Cycles; $c++) {
    foreach ($v in @(@{ n = $NameA; c = $ConfigA }, @{ n = $NameB; c = $ConfigB })) {
        Set-Content -Path $fsrCfg -Value $v.c -Encoding ASCII -NoNewline
        Start-Sleep -Seconds $SettleSeconds
        foreach ($shot in 1, 2) {
            & $py -I "$tools\wgc-snap.py" (Get-Hwnd) (Join-Path $OutDir ("{0}-{1}-{2}.png" -f $v.n, $c, $shot)) 2>&1 | Out-Null
            Start-Sleep -Milliseconds 400
        }
        "ciclo $c  $($v.n)"
    }
}
Set-Content -Path $fsrCfg -Value $ConfigA -Encoding ASCII -NoNewline
"capturas en $OutDir"
