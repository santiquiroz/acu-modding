param(
    [int]$AaMode = -1,
    [string]$Resolution = "",
    [int]$Stretching = -1,
    [int]$WindowMode = -1,
    [string]$Jitter = "",
    [string]$Fsr = "",
    [string]$FinalFsr = '',
    [switch]$Deploy,
    [switch]$NoRestart,
    [switch]$DumpFrame,
    [switch]$Hunt,
    [int]$SettleSeconds = 20,
    [string]$OutDir = "C:\personal\acu-modding\screenshots\upscale-$(Get-Date -Format 'yyyyMMdd-HHmmss')"
)
$ErrorActionPreference = 'Stop'
$tools = $PSScriptRoot
$docs = "$env:USERPROFILE\Documents\Assassin's Creed Unity"
$plugins = "C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin's Creed Unity\ACUFixes\plugins"
$py = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
$sceneBox = '1500', '200', '900', '500'
$uiBox = '20', '120', '700', '200'
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

function Stop-Acu {
    $p = Get-Process ACU -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $p) { return }
    [void]$p.CloseMainWindow()
    if (-not $p.WaitForExit(30000)) { Stop-Process -Id $p.Id -Force; [void]$p.WaitForExit(10000) }
    Start-Sleep -Seconds 4
}

function Set-AaMode([int]$Mode) {
    $ini = Join-Path $docs 'ACU.ini'
    $text = [IO.File]::ReadAllText($ini)
    [IO.File]::WriteAllText($ini, ($text -replace '(?m)^AntiAliasingMode=\d+', "AntiAliasingMode=$Mode"), [Text.Encoding]::ASCII)
    $xml = Join-Path $docs 'GFXSettings.ACU.xml'
    $utf16 = New-Object Text.UnicodeEncoding($false, $false)
    $gfx = [IO.File]::ReadAllText($xml, $utf16)
    [IO.File]::WriteAllText($xml, ($gfx -replace '(Name="AA" Registered="True" Type="Integer" Value=")\d+', "`${1}$Mode"), $utf16)
}

# ACU.ini [Graphics] + GFXSettings.ACU.xml <RESOLUTION>: Resolution "WxH" -> DisplayWidth/DisplayHeight; Stretching and WindowMode as is. Game must be closed.
function Set-Display([string]$Size, [int]$Stretch, [int]$Window) {
    $ini = Join-Path $docs 'ACU.ini'
    $text = [IO.File]::ReadAllText($ini)
    if ($Size) {
        $w, $h = $Size -split 'x'
        $text = $text -replace '(?m)^DisplayWidth=\d+', "DisplayWidth=$w" -replace '(?m)^DisplayHeight=\d+', "DisplayHeight=$h"
        $xml = Join-Path $docs 'GFXSettings.ACU.xml'
        $utf16 = New-Object Text.UnicodeEncoding($false, $false)
        $gfx = [IO.File]::ReadAllText($xml, $utf16) -replace '<RESOLUTION Width="\d+" Height="\d+"', "<RESOLUTION Width=`"$w`" Height=`"$h`""
        [IO.File]::WriteAllText($xml, $gfx, $utf16)
    }
    if ($Stretch -ge 0) { $text = $text -replace '(?m)^Stretching=\d+', "Stretching=$Stretch" }
    if ($Window -ge 0) { $text = $text -replace '(?m)^WindowMode=\d+', "WindowMode=$Window" }
    [IO.File]::WriteAllText($ini, $text, [Text.Encoding]::ASCII)
}

function Start-AcuInGame {
    for ($try = 1; $try -le 3; $try++) {
        & pwsh -NoProfile -File "$tools\acu-run.ps1" -SpamSeconds 75 -SpamKey 'ENTER,SPACE' -OutDir "$OutDir\launch$try" | Select-Object -Last 1
        if ($LASTEXITCODE -eq 0) { return $true }
        Stop-Acu
    }
    $false
}

function Save-Snap([string]$Name) {
    $p = Get-Process ACU | Where-Object { $_.MainWindowHandle -ne 0 } | Select-Object -First 1
    $file = Join-Path $OutDir "$Name.png"
    & $py -I "$tools\wgc-snap.py" ($p.MainWindowHandle.ToInt64()) $file | Out-Null
    $file
}

function Get-Shift([string]$A, [string]$B, [string[]]$Box) {
    & $py -I "$tools\img-shift.py" $A $B @Box
}

function Get-Bands([string]$A) {
    & $py -I "$tools\img-shift.py" --bands $A
}

function Get-Diff([string]$A, [string]$B) {
    & $py -I -c "import sys,numpy as n;from PIL import Image as I;a=n.asarray(I.open(sys.argv[1]).convert('L'),float);b=n.asarray(I.open(sys.argv[2]).convert('L'),float);print('mean abs diff %.2f' % n.abs(a-b).mean())" $A $B
}

# Pans the camera with the mouse while the plugin dumps two consecutive frames, then compares FSR's input and
# output and checks the motion vectors (tools/fsr-frame-dump.py).
function Save-FrameDump([string]$Name) {
    $dumpDir = Join-Path $OutDir $Name
    New-Item -ItemType Directory -Force -Path $dumpDir | Out-Null
    Remove-Item (Join-Path $plugins 'ACUUpscale-frame-*.raw') -ErrorAction SilentlyContinue
    $pan = Start-Process pwsh -ArgumentList '-NoProfile', '-File', "$tools\acu-keys.ps1", '-Keys', 'PAN900*3000' -PassThru -WindowStyle Hidden
    Start-Sleep -Milliseconds 800
    Set-Content -Path (Join-Path $plugins 'ACUUpscale-dumpframe.txt') -Value '' -NoNewline
    $deadline = (Get-Date).AddSeconds(15)
    while ((Get-ChildItem (Join-Path $plugins 'ACUUpscale-frame-depth1.raw') -ErrorAction SilentlyContinue).Length -lt 1 -and (Get-Date) -lt $deadline) { Start-Sleep -Milliseconds 300 }
    [void]$pan.WaitForExit(10000)
    Start-Sleep -Milliseconds 500
    Move-Item (Join-Path $plugins 'ACUUpscale-frame-*.raw') $dumpDir -Force
    $line = Select-String -Path (Join-Path $plugins 'ACUUpscale.log') -Pattern 'upscale frame dump 0: (\d+)x(\d+)' | Select-Object -Last 1
    if (-not $line) { 'frame dump: no log line'; return }
    & $py -I "$tools\fsr-frame-dump.py" $dumpDir $line.Matches[0].Groups[1].Value $line.Matches[0].Groups[2].Value --png
}

function Read-Fps {
    $file = Join-Path $plugins 'ACUUpscale-fps.txt'
    $before = Get-Date
    while (((Get-Date) - $before).TotalSeconds -lt 6) {
        if ((Test-Path $file) -and (Get-Item $file).LastWriteTime -gt $before) { return (Get-Content $file) }
        Start-Sleep -Milliseconds 300
    }
    'fps file not updated'
}

$ollamaToggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
# The user may have paused Ollama on purpose; only bring it back if this run stopped it.
$ollamaWasRunning = [bool](Get-Process -Name 'ollama', 'ollama app' -ErrorAction SilentlyContinue)
$fsrFile = Join-Path $plugins 'ACUUpscale-fsr.txt'
try {
    & $ollamaToggle pause
    Remove-Item (Join-Path $plugins 'ACUUpscale-jitter.txt') -ErrorAction SilentlyContinue
    Remove-Item $fsrFile -ErrorAction SilentlyContinue
    $running = Get-Process ACU -ErrorAction SilentlyContinue
    if (-not ($NoRestart -and $running)) { Stop-Acu }
    if ($Deploy -and -not $NoRestart) {
        & pwsh -NoProfile -File "$tools\build-upscale.ps1" -Deploy 2>&1 | Where-Object { $_ -match '^OK |error|falló' }
        if ($LASTEXITCODE -ne 0) { 'BUILD FAILED'; exit 1 }
    }
    if ($AaMode -ge 0) { Set-AaMode $AaMode; "AA=$AaMode" }
    if ($Resolution -or $Stretching -ge 0 -or $WindowMode -ge 0) {
        Set-Display $Resolution $Stretching $WindowMode
        Select-String -Path (Join-Path $docs 'ACU.ini') -Pattern '^(DisplayWidth|DisplayHeight|Stretching|WindowMode)=' | ForEach-Object { $_.Line }
    }
    if (-not ($NoRestart -and $running) -and -not (Start-AcuInGame)) { 'NO_GAMEPLAY'; exit 2 }
    Start-Sleep -Seconds $SettleSeconds
    if ($Hunt) {
        $logFile = Join-Path $plugins 'ACUUpscale.log'
        $before = if (Test-Path $logFile) { @(Get-Content $logFile).Count } else { 0 }
        Set-Content -Path (Join-Path $plugins 'ACUUpscale-hunt.txt') -Value '' -NoNewline
        $deadline = (Get-Date).AddSeconds(30)
        $done = $false
        while ((Get-Date) -lt $deadline) {
            if ((Test-Path $logFile) -and ((Get-Content $logFile | Select-Object -Skip $before) -match 'hunt: done')) { $done = $true; break }
            Start-Sleep -Milliseconds 500
        }
        if (Test-Path $logFile) { Get-Content $logFile | Select-Object -Skip $before | Where-Object { $_ -match 'hunt:' } }
        if (-not $done) { 'HUNT TIMEOUT'; exit 3 }
        "OUT $OutDir"
        exit 0
    }
    1..3 | ForEach-Object { "fps: $(Read-Fps)" }
    $base = Save-Snap 'base'
    $n = 0
    $JitterSpecs = @($Jitter -split ";" | Where-Object { $_.Trim() })
    foreach ($spec in $JitterSpecs) {
        $n++
        Set-Content -Path (Join-Path $plugins 'ACUUpscale-jitter.txt') -Value $spec -NoNewline
        Start-Sleep -Milliseconds 2500
        $shot = Save-Snap "jitter$n"
        "jitter '$spec': $(Get-Bands $shot) | scene $(Get-Shift $base $shot $sceneBox) | ui $(Get-Shift $base $shot $uiBox) | fps: $(Read-Fps)"
    }
    if ($JitterSpecs.Count -gt 0) {
        Remove-Item (Join-Path $plugins 'ACUUpscale-jitter.txt')
        Start-Sleep -Milliseconds 2500
        $after = Save-Snap 'after'
        "jitter off: scene $(Get-Shift $base $after $sceneBox) | ui $(Get-Shift $base $after $uiBox)"
    }
    $FsrSpecs = @($Fsr -split ";" | Where-Object { $_.Trim() })
    $m = 0
    foreach ($spec in $FsrSpecs) {
        $m++
        Set-Content -Path $fsrFile -Value $spec -NoNewline
        Start-Sleep -Seconds 5
        $fsrShot = Save-Snap "fsr$m"
        Start-Sleep -Milliseconds 700
        $fsrShot2 = Save-Snap "fsr$m-b"
        "fsr '$spec': fps: $(Read-Fps) | scene $(Get-Shift $base $fsrShot $sceneBox) | vs base $(Get-Diff $base $fsrShot) | stability $(Get-Diff $fsrShot $fsrShot2)"
        if ($DumpFrame) { Save-FrameDump "dump$m" }
    }
    if ($FsrSpecs.Count -gt 0) {
        Remove-Item $fsrFile
        Start-Sleep -Seconds 3
        $fsrOff = Save-Snap 'fsr-off'
        Start-Sleep -Milliseconds 700
        $fsrOff2 = Save-Snap 'fsr-off-b'
        "fsr off: fps: $(Read-Fps) | vs base $(Get-Diff $base $fsrOff) | stability $(Get-Diff $fsrOff $fsrOff2)"
    }
    if ($FinalFsr) { Set-Content -Path $fsrFile -Value $FinalFsr -NoNewline; "control file left: $FinalFsr" }
    '--- ACUUpscale.log (tail)'
    Get-Content (Join-Path $plugins 'ACUUpscale.log') -Tail 25 | ForEach-Object { if ($_.Length -gt 600) { $_.Substring(0, 600) + '...' } else { $_ } }
    "OUT $OutDir"
}
finally {
    try {
        if ($ollamaWasRunning) { & $ollamaToggle resume }
    }
    catch {
        Write-Output "WARN: no se pudo reanudar Ollama: $($_.Exception.Message)"
    }
}
