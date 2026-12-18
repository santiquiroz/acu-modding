# Separa lo que pone FSR de lo que pone ReShade en los tres sintomas visuales.
# Misma escena y mismo punto para las cuatro combinaciones: FSR on/off x ReShade on/off.
# ReShade se alterna con Bloq Despl, que es como lo alterna el resto de los arneses del repo.
param(
    [string]$OutDir = (Join-Path $env:TEMP "acu-reshade-$(Get-Date -Format 'HHmmss')"),
    [string]$FsrOn = 'on jitter framegen hudless nr nr_small nr_reuse=6',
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

function Get-Pos {
    $line = @(Send-Scene @('pos') 1) | Where-Object { $_ -match 'scene: pos' } | Select-Object -Last 1
    if ($line -match 'pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+)') {
        return [pscustomobject]@{ X = [double]$Matches[1]; Y = [double]$Matches[2]; Z = [double]$Matches[3] }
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

'esperando a estar en partida...'
$pos = $null
$t0 = Get-Date
while (-not $pos -and ((Get-Date) - $t0).TotalSeconds -lt 300) {
    $pos = Get-Pos
    if ($pos) { break }
    Keys 'ENTER'
    Start-Sleep -Seconds 4
}
if (-not $pos) { 'nunca entro en partida'; if ($ollamaWasRunning) { & $toggle resume | Out-Null }; exit 2 }
$start = $pos
Send-Scene @('weather clear') 6 | Out-Null
Send-Scene @('tod day') 5 | Out-Null
Send-Scene @("teleport $Spot") 10 | Out-Null
"escena fijada en $Spot (dia, despejado)"

function Snap([string]$name) {
    & $py -I "$tools\wgc-snap.py" $hwnd (Join-Path $OutDir "$name.png") 2>&1 | Out-Null
}

function Capture([string]$slug) {
    # Sin esto la camara queda mirando a otro lado en cada variante y el grano deja de ser comparable.
    Send-Scene @("teleport $Spot") 8 | Out-Null
    Snap "$slug-juego-1"; Start-Sleep -Milliseconds 600; Snap "$slug-juego-2"
    Keys 'ESC'; Start-Sleep -Milliseconds 2200
    Snap "$slug-pausa-1"; Start-Sleep -Milliseconds 600; Snap "$slug-pausa-2"
    Keys 'ESC'; Start-Sleep -Milliseconds 2200
    Keys 'V'; Start-Sleep -Milliseconds 1800
    Snap "$slug-aguila-1"; Start-Sleep -Milliseconds 600; Snap "$slug-aguila-2"
    Keys 'V'; Start-Sleep -Milliseconds 1200
}

# ReShade arranca encendido; cada Bloq Despl lo alterna, asi que el orden importa y se deja como se encontro.
$reshadeOn = $true
function Set-ReShade([bool]$wanted) {
    if ($script:reshadeOn -ne $wanted) { Keys 'SCROLL'; Start-Sleep -Milliseconds 1500; $script:reshadeOn = $wanted }
}

foreach ($fsr in @(@{ slug = 'fsr'; cfg = $FsrOn }, @{ slug = 'nofsr'; cfg = 'off' })) {
    Set-Content -Path $fsrCfg -Value $fsr.cfg -Encoding ASCII -NoNewline
    Start-Sleep -Seconds $SettleSeconds
    foreach ($rs in @($true, $false)) {
        Set-ReShade $rs
        $slug = "$($fsr.slug)-$(if ($rs) { 'rs' } else { 'nors' })"
        "=== $slug : FSR '$($fsr.cfg)' / ReShade $(if ($rs) { 'on' } else { 'off' })"
        Capture $slug
    }
}

Set-ReShade $true
Set-Content -Path $fsrCfg -Value $FsrOn -Encoding ASCII -NoNewline
Send-Scene @("teleport $($start.X) $($start.Y) $($start.Z)", 'weather free') 6 | Out-Null
if ($ollamaWasRunning) { & $toggle resume | Out-Null; 'ollama: reanudado' }
"capturas en $OutDir"
