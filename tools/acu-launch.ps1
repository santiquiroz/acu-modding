param([int]$MaxTries = 5, [int]$SafeAfterSeconds = 60, [int]$WindowTimeoutSeconds = 240)

# The AMD D3D12 driver crashes ACU only during the startup GPU probe (first ~60 s); after that it is stable.
function Wait-AcuWindow {
    $t0 = Get-Date
    do {
        Start-Sleep -Milliseconds 500
        $p = Get-Process ACU -ErrorAction SilentlyContinue | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    } until ($p -or ((Get-Date) - $t0).TotalSeconds -gt $WindowTimeoutSeconds)
    $p
}

function Test-SurvivesStartup([System.Diagnostics.Process]$Process) {
    while (((Get-Date) - $Process.StartTime).TotalSeconds -lt $SafeAfterSeconds) {
        $Process.Refresh()
        if ($Process.HasExited) { return $false }
        Start-Sleep -Seconds 1
    }
    $true
}

for ($try = 1; $try -le $MaxTries; $try++) {
    Start-Process 'uplay://launch/720/0'
    $acu = Wait-AcuWindow
    if (-not $acu) { "Intento ${try}: no apareció la ventana del juego"; exit 1 }
    if (Test-SurvivesStartup $acu) { "Intento ${try}: juego estable"; exit 0 }
    "Intento ${try}: crash al arrancar, relanzando"
    Start-Sleep -Seconds 6
}
"Sin éxito tras $MaxTries intentos"
exit 2
