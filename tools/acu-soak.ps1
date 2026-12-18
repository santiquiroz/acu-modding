# Prueba de aguante: deja una config en ACUUpscale-fsr.txt, lanza el juego, lo vigila y resume el desenlace.
param(
    [Parameter(Mandatory = $true)][string]$Config,
    [string]$Label = 'test',
    [int]$Minutes = 6,
    [int]$MaxLaunches = 3
)

$ErrorActionPreference = 'Stop'
$game = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity"
$plugins = Join-Path $game 'ACUFixes\plugins'
$fsrCfg = Join-Path $plugins 'ACUUpscale-fsr.txt'
$upLog = Join-Path $plugins 'ACUUpscale.log'
$nrLog = Join-Path $plugins 'acu_nr_bridge.log'
$outDir = Join-Path $env:TEMP 'acu-runs'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

function Stop-Acu {
    $p = Get-Process ACU -ErrorAction SilentlyContinue
    if ($p) { $p | Stop-Process -Force -ErrorAction SilentlyContinue; Start-Sleep -Seconds 4 }
}

function Move-OldLog([string]$path, [string]$suffix) {
    if (Test-Path $path) {
        Move-Item $path (Join-Path $outDir ((Split-Path $path -Leaf) + ".$suffix.log")) -Force -ErrorAction SilentlyContinue
    }
}

# Ollama compite por la GPU y falsea la medida; Corral descarga el modelo al detectar un juego.
# El que ocupa VRAM es el runner (llama-server), no el demonio: con el modelo descargado el demonio sobra.
function Get-RunnerCount { @(Get-Process -Name 'llama*' -ErrorAction SilentlyContinue).Count }
function Get-OllamaCount { @(Get-Process -Name 'ollama*' -ErrorAction SilentlyContinue).Count }

Stop-Acu
$corral = [bool](Get-Process corral -ErrorAction SilentlyContinue)
$ollamaAtStart = Get-OllamaCount
$ollamaSeen = 0
$tag = "$Label-$((Get-Date).ToString('HHmmss'))"
Move-OldLog $upLog $tag
Move-OldLog $nrLog $tag
Set-Content -Path $fsrCfg -Value $Config -Encoding ASCII -NoNewline
$t0 = Get-Date

"=== PRUEBA $tag ==="
"config: $Config"
"inicio: $($t0.ToString('HH:mm:ss'))  duracion objetivo: $Minutes min"
"corral: $(if ($corral) { 'activo' } else { 'NO ESTA CORRIENDO' })  |  al empezar: $ollamaAtStart ollama, $(Get-RunnerCount) runner(s) con modelo en VRAM"

$verdict = 'desconocido'
$startCrashes = 0
$acu = $null

for ($try = 1; $try -le $MaxLaunches; $try++) {
    Start-Process 'uplay://launch/720/0' | Out-Null
    $tWait = Get-Date
    do {
        Start-Sleep -Milliseconds 700
        $acu = Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    } until ($acu -or ((Get-Date) - $tWait).TotalSeconds -gt 180)

    if (-not $acu) { "  intento ${try}: no aparecio la ventana en 180 s"; $startCrashes++; continue }
    "  intento ${try}: ventana a los $([int]((Get-Date) - $tWait).TotalSeconds) s (pid $($acu.Id))"

    # El driver D3D12 de AMD solo tumba el juego durante el sondeo de arranque (primer minuto).
    $survived = $true
    while (((Get-Date) - $tWait).TotalSeconds -lt 60) {
        Start-Sleep -Seconds 2
        $acu.Refresh()
        if ($acu.HasExited) { $survived = $false; break }
    }
    if ($survived) { break }
    "  intento ${try}: CRASH en el arranque (<60 s)"
    $startCrashes++
    $acu = $null
    Start-Sleep -Seconds 6
}

if (-not $acu -or $acu.HasExited) {
    $verdict = "CRASH-ARRANQUE (intentos fallidos: $startCrashes)"
} else {
    "  estable tras el sondeo; vigilando..."
    $deadline = (Get-Date).AddMinutes($Minutes)
    $notResponding = 0
    $lastLen = 0
    $frozenLog = 0
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Seconds 5
        $acu.Refresh()
        if ($acu.HasExited) { $verdict = "CRASH a los $([int]((Get-Date) - $t0).TotalSeconds) s"; break }
        if (-not $acu.Responding) { $notResponding++ } else { $notResponding = 0 }
        if ((Get-RunnerCount) -gt 0) { ++$ollamaSeen }
        $len = (Get-Item $upLog -ErrorAction SilentlyContinue).Length
        if ($len -eq $lastLen) { $frozenLog++ } else { $frozenLog = 0 }
        $lastLen = $len
        if ($notResponding -ge 4) { $verdict = "CUELGUE (no responde 20 s) a los $([int]((Get-Date) - $t0).TotalSeconds) s"; break }
        if ($frozenLog -ge 6) { $verdict = "LOG CONGELADO 30 s a los $([int]((Get-Date) - $t0).TotalSeconds) s"; break }
    }
    if ($verdict -eq 'desconocido') { $verdict = "OK ($Minutes min sin incidentes)" }
}

"--- veredicto: $verdict"
"--- ollama durante la prueba: $(if ($ollamaSeen -eq 0) { 'sin runner en VRAM en ninguna muestra' } else { "RUNNER VIVO en $ollamaSeen muestras (medida contaminada)" })"

$events = Get-WinEvent -FilterHashtable @{LogName = 'Application'; StartTime = $t0; Id = 1001 } -ErrorAction SilentlyContinue |
    Where-Object { $_.Message -match 'LiveKernelEvent' }
"--- live kernel events tras el inicio: $(@($events).Count)"
foreach ($e in $events) { "    $($e.TimeCreated.ToString('HH:mm:ss')) $((($e.Message -split "`r?`n") | Where-Object { $_ -match 'Dep' } | Select-Object -First 1))" }

if (Test-Path $nrLog) { "--- acu_nr_bridge.log (ultimas 8)"; Get-Content $nrLog -Tail 8 -Encoding UTF8 | ForEach-Object { "    $_" } }
if (Test-Path $upLog) {
    "--- ACUUpscale.log: $([int]((Get-Item $upLog).Length / 1MB)) MB"
    $keep = 'scene size|FSR context created|frame generation|FSR neural|internal resolution|device removed|fence failure|presenter failed|real swapchain|upscale: render'
    Get-Content $upLog -Encoding UTF8 | Select-String -Pattern $keep | ForEach-Object { "    $($_.Line)" } | Select-Object -First 30
    "--- presenter (ultimas 4)"
    Get-Content $upLog -Encoding UTF8 | Select-String -Pattern '^presenter:' | Select-Object -Last 4 | ForEach-Object { "    $($_.Line)" }
}

Stop-Acu
"=== fin $tag ==="
