# Captura los tres sintomas visuales (escena, menu de pausa, vista de aguila) para cada config de FSR.
# Dos capturas seguidas por escenario: con la escena quieta, la diferencia entre ambas mide el temblor.
param(
    [string]$Configs = 'on jitter framegen hudless nr nr_small nr_reuse=6',
    [string]$OutDir = (Join-Path $env:TEMP "acu-visual-$(Get-Date -Format 'HHmmss')"),
    [int]$SettleSeconds = 6,
    [string]$Spot = '1200.23 150.99 39.00',
    [switch]$KeepOllama
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$log = Join-Path $plugins 'ACUUpscale.log'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$toggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Get-Acu { Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1 }
function Get-LogCount { if (Test-Path $log) { @(Get-Content $log).Count } else { 0 } }

function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    $skip = Get-LogCount
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
    @(Get-Content $log | Select-Object -Skip $skip | Where-Object { $_ -match 'scene:' })
}

# Que `pos` conteste es la unica senal fiable de que el jugador esta en el mundo y no en un menu o una carga.
function Get-Pos {
    $line = @(Send-Scene @('pos') 1) | Where-Object { $_ -match 'scene: pos' } | Select-Object -Last 1
    if ($line -match 'pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)') {
        $p = [pscustomobject]@{ X = [double]$Matches[1]; Y = [double]$Matches[2]; Z = [double]$Matches[3] }
        # En el menu principal y durante la carga la posicion sale 0 0 0: eso no es estar en partida.
        if ($p.X -ne 0 -or $p.Y -ne 0 -or $p.Z -ne 0) { return $p }
    }
    $null
}

function Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k -GapMs 120 | Out-Null }

$ollamaWasRunning = $false
if (-not $KeepOllama -and (Test-Path $toggle)) {
    $ollamaWasRunning = [bool](Get-Process -Name 'ollama', 'ollama app' -ErrorAction SilentlyContinue)
    if ($ollamaWasRunning) { & $toggle pause | Out-Null; 'ollama: pausado para la prueba' } else { 'ollama: ya estaba pausado' }
}

if (-not (Get-Acu)) {
    'lanzando el juego...'
    Start-Process 'uplay://launch/720/0'
    $t0 = Get-Date
    while (-not (Get-Acu) -and ((Get-Date) - $t0).TotalSeconds -lt 240) { Start-Sleep -Seconds 2 }
}
$acu = Get-Acu
if (-not $acu) { 'no hay ventana del juego'; exit 1 }
$hwnd = $acu.MainWindowHandle.ToInt64()

'esperando a estar en partida (pos tiene que contestar)...'
$pos = $null
$t0 = Get-Date
while (-not $pos -and ((Get-Date) - $t0).TotalSeconds -lt 300) {
    $pos = Get-Pos
    if ($pos) { break }
    Keys 'ENTER'
    Start-Sleep -Seconds 4
}
if (-not $pos) { 'nunca entro en partida'; if ($ollamaWasRunning) { & $toggle resume | Out-Null }; exit 2 }
"en partida: $($pos.X) $($pos.Y) $($pos.Z)"

$start = $pos
Send-Scene @('weather clear') 6 | Out-Null
Send-Scene @('tod day') 5 | Out-Null
Send-Scene @("teleport $Spot") 10 | Out-Null
"escena fijada en $Spot (dia, despejado)"

function Snap([string]$name) {
    $f = Join-Path $OutDir "$name.png"
    # El juego recrea su ventana al entrar en partida: un handle guardado al principio captura la nada.
    $h = (Get-Acu).MainWindowHandle.ToInt64()
    & $py -I "$tools\wgc-snap.py" $h $f 2>&1 | Out-Null
    if (-not (Test-Path $f)) { "    AVISO: fallo la captura $name" }
    $f
}

$i = 0
foreach ($cfg in ($Configs -split ';' | ForEach-Object Trim | Where-Object { $_ })) {
    $i++
    $slug = 'c{0:D2}' -f $i
    Set-Content -Path $fsrCfg -Value $cfg -Encoding ASCII -NoNewline
    Start-Sleep -Seconds $SettleSeconds
    # Sin esto la camara queda mirando a otro lado en cada config y el grano deja de ser comparable.
    Send-Scene @("teleport $Spot") 8 | Out-Null
    "=== $slug : $cfg"

    Snap "$slug-juego-1" | Out-Null; Start-Sleep -Milliseconds 600; Snap "$slug-juego-2" | Out-Null

    Keys 'ESC'; Start-Sleep -Milliseconds 2000
    Snap "$slug-pausa-1" | Out-Null; Start-Sleep -Milliseconds 600; Snap "$slug-pausa-2" | Out-Null
    Keys 'ESC'; Start-Sleep -Milliseconds 2000

    # La vista de aguila es un toggle: si la tecla se pierde, el estado queda invertido y las capturas
    # salen etiquetadas al reves. Se comprueba por el tinte en vez de confiar en la pulsacion.
    & pwsh -NoProfile -File "$tools\acu-eagle-toggle.ps1" -Estado on | ForEach-Object { "    $_" }
    Snap "$slug-aguila-1" | Out-Null; Start-Sleep -Milliseconds 600; Snap "$slug-aguila-2" | Out-Null
    & pwsh -NoProfile -File "$tools\acu-eagle-toggle.ps1" -Estado off | ForEach-Object { "    $_" }
}

Send-Scene @("teleport $($start.X) $($start.Y) $($start.Z)", 'weather free') 6 | Out-Null
if ($ollamaWasRunning) { & $toggle resume | Out-Null; 'ollama: reanudado' }
"capturas en $OutDir"
