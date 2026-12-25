# Captura cuadros de entrada de la red neuronal en varios lugares, horas y climas (PC inactiva, sin usuario).
# capture-frames.ps1 solo recorre el tejado de inicio con su luz; la red no veía noche, lluvia, calle ni interiores.
param(
    [int]$PerScene = 18,
    [int]$MinIdleSeconds = 180,
    [string]$Resolution = '1760x990',
    [string]$OutDir = "$env:LOCALAPPDATA\acu-modding\nr\train\frames-game-$(Get-Date -Format yyyyMMdd-HHmmss)"
)
$ErrorActionPreference = 'Stop'
$tools = Split-Path $PSScriptRoot -Parent
$game = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity"
$saves = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\savegames'
$plugins = Join-Path $game 'ACUFixes\plugins'
$fsrFile = Join-Path $plugins 'ACUUpscale-fsr.txt'
$sceneFile = Join-Path $plugins 'ACUUpscale-scene.txt'
$dumpFlag = Join-Path $plugins 'ACUUpscale-dumpframe.txt'
$log = Join-Path $plugins 'ACUUpscale.log'
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$ollamaToggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
$docs = Join-Path ([Environment]::GetFolderPath('MyDocuments')) "Assassin's Creed Unity"
$ini = Join-Path $docs 'ACU.ini'
$xml = Join-Path $docs 'GFXSettings.ACU.xml'
$utf16 = New-Object Text.UnicodeEncoding($false, $false)
$bastille = '1200.23 150.99 39.00'
$seasons = @{ morning = '0x7f5f1bb41'; day = '0x7f5f1bc0b'; evening = '0x7f5f1bc07'; night = '0x7f5f1bc03' }
$conditions = @('morning clear', 'day clear', 'day cloudy', 'day heavyrain', 'evening clear', 'evening lightrain', 'night clear', 'night heavyrain')

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class SceneIdle {
    [StructLayout(LayoutKind.Sequential)] struct LASTINPUTINFO { public uint cbSize; public uint dwTime; }
    [DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LASTINPUTINFO i);
    public static uint Ms() {
        LASTINPUTINFO i = new LASTINPUTINFO();
        i.cbSize = (uint)Marshal.SizeOf(i);
        if (!GetLastInputInfo(ref i)) return 0;
        return unchecked((uint)Environment.TickCount - i.dwTime);
    }
}
"@

function Stop-Acu {
    $p = Get-Process ACU -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return }
    [void]$p.CloseMainWindow()
    if (-not $p.WaitForExit(40000)) { $p | Stop-Process -Force; [void]$p.WaitForExit(10000) }
    Start-Sleep -Seconds 5
}

function Send-Scene([string[]]$Lines, [int]$WaitSeconds = 3) {
    $skip = if (Test-Path $log) { @(Get-Content $log).Count } else { 0 }
    Set-Content -Path $sceneFile -Value $Lines
    $deadline = (Get-Date).AddSeconds(10)
    while ((Test-Path $sceneFile) -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 200 }
    Start-Sleep -Seconds $WaitSeconds
    if (Test-Path $log) { @(Get-Content $log | Select-Object -Skip $skip | Where-Object { $_ -match 'scene:' }) }
}

function Get-Pos {
    $line = @(Send-Scene @('pos') 1) | Where-Object { $_ -match 'scene: pos' } | Select-Object -Last 1
    if ($line -match 'pos (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) season (\S+)') {
        $p = [pscustomobject]@{ Text = "$($Matches[1]) $($Matches[2]) $($Matches[3])"; X = [double]$Matches[1]; Y = [double]$Matches[2]; Season = $Matches[4] }
        if ($p.X -ne 0 -or $p.Y -ne 0) { return $p }
    }
    $null
}

function Send-Keys([string]$k) { & pwsh -NoProfile -File "$tools\acu-keys.ps1" -Keys $k 2>&1 | Out-String }

function Enter-Game {
    for ($try = 1; $try -le 3; $try++) {
        Start-Process -FilePath (Join-Path $game 'ACU.exe') -WorkingDirectory $game
        Start-Sleep -Seconds 60
        $deadline = (Get-Date).AddSeconds(180)
        while ((Get-Process ACU -ErrorAction SilentlyContinue) -and (Get-Date) -lt $deadline) {
            $p = Get-Pos
            if ($p) { return $p }
            Send-Keys 'ENTER' | Out-Null
            Start-Sleep -Seconds 4
        }
        Stop-Acu
    }
    $null
}

function Set-Season([string]$Name) {
    foreach ($try in 1..12) {
        Send-Scene @("tod $Name") 5 | Out-Null
        if ((Get-Pos).Season -eq $seasons[$Name]) { return $true }
    }
    $false
}

function Set-Display([int]$w, [int]$h) {
    $t = [IO.File]::ReadAllText($ini) -replace '(?m)^DisplayWidth=\d+', "DisplayWidth=$w" -replace '(?m)^DisplayHeight=\d+', "DisplayHeight=$h" `
        -replace '(?m)^Stretching=\d+', 'Stretching=1' -replace '(?m)^WindowMode=\d+', 'WindowMode=1'
    [IO.File]::WriteAllText($ini, $t, [Text.Encoding]::ASCII)
    $x = [IO.File]::ReadAllText($xml, $utf16) -replace '<RESOLUTION Width="\d+" Height="\d+"', "<RESOLUTION Width=`"$w`" Height=`"$h`""
    [IO.File]::WriteAllText($xml, $x, $utf16)
}

# En la calle se camina; en la torre y la galería solo se dan pasos cortos para no caer.
function Get-Move([Random]$r, [bool]$walk) {
    $keys = 'PAN{0}*{1}' -f $r.Next(-1500, 1501), $r.Next(300, 1001)
    $roll = $r.NextDouble()
    if ($walk) {
        if ($roll -lt 0.70) { return "$keys,W*$($r.Next(1500, 5001))" }
        return "$keys,$(('S', 'A', 'D')[$r.Next(3)])*$($r.Next(500, 2001))"
    }
    if ($roll -lt 0.35) { return "$keys,$(('W', 'S', 'A', 'D')[$r.Next(4)])*$($r.Next(200, 501))" }
    $keys
}

function Save-Frame([string]$Png) {
    Remove-Item (Join-Path $plugins 'ACUUpscale-frame-*.raw') -ErrorAction SilentlyContinue
    Set-Content -Path $dumpFlag -Value '' -NoNewline
    $raw = Join-Path $plugins 'ACUUpscale-frame-in0.raw'
    $deadline = (Get-Date).AddSeconds(10)
    while ((Get-Date) -lt $deadline) {
        Start-Sleep -Milliseconds 200
        if (-not (Test-Path $raw)) { continue }
        $line = Select-String -Path $log -Pattern 'upscale frame dump 0: (\d+)x(\d+)' | Select-Object -Last 1
        if (-not $line) { continue }
        $w = [int]$line.Matches[0].Groups[1].Value; $h = [int]$line.Matches[0].Groups[2].Value
        if ((Get-Item $raw).Length -lt [long]$w * $h * 4) { continue }
        # Umbral bajo a propósito: de noche casi todo es oscuro; solo se descartan cuadros negros o planos.
        & $py -I "$tools\nr\dump_to_frame.py" $raw $w $h $Png --min-mean 5 --min-std 5 | Out-Null
        return $LASTEXITCODE -eq 0
    }
    $false
}

if ([SceneIdle]::Ms() -lt $MinIdleSeconds * 1000) { 'capture-scenes: usuario activo'; exit 3 }
Stop-Acu
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$backup = Join-Path $env:LOCALAPPDATA "acu-modding\saves-backup\$(Get-Date -Format yyyyMMdd-HHmmss)"
foreach ($s in Get-ChildItem $saves -Recurse -Directory | Where-Object Name -eq '720') {
    $dest = Join-Path $backup $s.Parent.Name
    New-Item -ItemType Directory -Force $dest | Out-Null
    Copy-Item $s.FullName $dest -Recurse -Force
}
if (-not (Test-Path $backup)) { throw 'sin respaldo de la partida' }
"partida respaldada en $backup"

$fsrSaved = if (Test-Path $fsrFile) { [IO.File]::ReadAllBytes($fsrFile) } else { $null }
$iniSaved = [IO.File]::ReadAllBytes($ini)
$xmlSaved = [IO.File]::ReadAllBytes($xml)
$ollamaWasRunning = [bool](Get-Process -Name 'ollama', 'ollama app' -ErrorAction SilentlyContinue)
$total = 0
$exitCode = 1
$rand = [Random]::new()
$start = $null
try {
    & $ollamaToggle pause | Out-Null
    $w, $h = $Resolution -split 'x'
    Set-Display $w $h
    Set-Content -Path $fsrFile -Value 'on jitter' -NoNewline
    $start = Enter-Game
    if (-not $start) { 'NO_GAMEPLAY'; exit 2 }
    "inicio $($start.Text) season $($start.Season)"
    $spots = @(
        @{ Name = 'torre'; At = $bastille; Walk = $false },
        @{ Name = 'calle'; At = $start.Text; Walk = $true },
        @{ Name = 'nave'; At = '601.65 -33.33 19.37'; Walk = $false }
    )
    :all foreach ($c in $conditions) {
        $tod, $weather = $c -split ' '
        # La misión activa fija la hora cerca de Notre-Dame: se cambia desde la Bastilla.
        Send-Scene @("teleport $bastille") 8 | Out-Null
        $ok = Set-Season $tod
        Send-Scene @("weather $weather") 8 | Out-Null
        foreach ($s in $spots) {
            Send-Scene @("teleport $($s.At)") 9 | Out-Null
            $saved = 0
            for ($i = 0; $i -lt $PerScene; $i++) {
                if (-not (Get-Process ACU -ErrorAction SilentlyContinue)) { 'el juego se cerró'; break all }
                if ($i -gt 0 -and -not $s.Walk -and $i % 6 -eq 0) { Send-Scene @("teleport $($s.At)") 4 | Out-Null }
                if ((Send-Keys (Get-Move $rand $s.Walk)) -match 'not in the foreground') { 'ventana sin foco'; break all }
                Start-Sleep -Milliseconds 1500
                if ([SceneIdle]::Ms() -lt 1200) { 'entrada del usuario: se detiene'; break all }
                if (Save-Frame (Join-Path $OutDir "$tod-$weather-$($s.Name)-$('{0:00}' -f $i).png")) { $saved++ }
            }
            $total += $saved
            $p = Get-Pos
            "$tod $weather $($s.Name): $saved/$PerScene hora=$ok fin=$($p.Text) season=$($p.Season)"
        }
    }
    if ($total -gt 0) { $exitCode = 0 }
}
finally {
    if ($start -and (Get-Process ACU -ErrorAction SilentlyContinue)) {
        $original = $seasons.Keys | Where-Object { $seasons[$_] -eq $start.Season } | Select-Object -First 1
        if ($original) { Send-Scene @("teleport $bastille") 6 | Out-Null; [void](Set-Season $original) }
        Send-Scene @("teleport $($start.Text)", 'weather free') 5 | Out-Null
    }
    Stop-Acu
    [IO.File]::WriteAllBytes($ini, $iniSaved)
    [IO.File]::WriteAllBytes($xml, $xmlSaved)
    if ($fsrSaved) { [IO.File]::WriteAllBytes($fsrFile, $fsrSaved) } else { Remove-Item $fsrFile -ErrorAction SilentlyContinue }
    Remove-Item $sceneFile, $dumpFlag, (Join-Path $plugins 'ACUUpscale-frame-*.raw') -ErrorAction SilentlyContinue
    if ($ollamaWasRunning) { & $ollamaToggle resume | Out-Null }
}
"capture-scenes: $total cuadros en $OutDir"
exit $exitCode
