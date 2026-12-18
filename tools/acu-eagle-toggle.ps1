# Pone la vista de aguila en el estado pedido y lo comprueba, en vez de confiar en la tecla.
# La vista es un toggle con V: si una pulsacion se pierde, el estado queda invertido el resto de la
# prueba y las capturas salen etiquetadas al reves (paso de verdad: una tanda entera midio "juego"
# con la vista puesta). El tinte azul (B-R) dice el estado real.
param(
    [Parameter(Mandatory)][ValidateSet('on', 'off')][string]$Estado,
    [int]$Intentos = 3,
    [double]$Umbral = 40.0
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$tmp = Join-Path $env:TEMP 'acu-eagle-probe.png'

function Get-Hwnd { (Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1).MainWindowHandle.ToInt64() }

function Get-Tint {
    Remove-Item $tmp -ErrorAction SilentlyContinue
    & $py -I "$tools\wgc-snap.py" (Get-Hwnd) $tmp 2>&1 | Out-Null
    if (-not (Test-Path $tmp)) { return $null }
    [double](& $py -I "$tools\nr\tint.py" $tmp)
}

$quiere = $Estado -eq 'on'
for ($i = 0; $i -le $Intentos; $i++) {
    $t = Get-Tint
    if ($null -eq $t) { 'no se pudo capturar para medir el tinte'; exit 1 }
    $puesta = $t -gt $Umbral
    if ($puesta -eq $quiere) { "vista de aguila $Estado (tinte B-R $([math]::Round($t,1)))"; exit 0 }
    if ($i -eq $Intentos) { break }
    & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys 'V' -GapMs 150 | Out-Null
    Start-Sleep -Milliseconds 1800
}
"no se pudo poner la vista de aguila en '$Estado' tras $Intentos intentos (tinte B-R $([math]::Round((Get-Tint),1)))"
exit 2
