[CmdletBinding()]
param(
    [string]$GameDir = 'C:\Program Files (x86)\Ubisoft\Ubisoft Game Launcher\games\Assassin''s Creed Unity',
    [string]$Preset = '',
    [int]$Seconds = 240,
    [int]$CaptureEvery = 20,
    [string]$OutDir = "C:\personal\acu-modding\screenshots\run-$(Get-Date -Format 'yyyyMMdd-HHmmss')",
    [string]$TargetDisplay = '\\.\DISPLAY1',
    [string[]]$KeySchedule = @(),
    [int]$IdleGateSeconds = 180,
    [switch]$AllowBrowserForeground,
    # Only when the user explicitly asks to run while present: skips idle gate, foreground check and abort-on-input.
    [switch]$NoUserGuard
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing

$nativeCode = @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class AcuTestNative
{
    [StructLayout(LayoutKind.Sequential)]
    public struct RECT
    {
        public int Left;
        public int Top;
        public int Right;
        public int Bottom;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct LASTINPUTINFO
    {
        public uint cbSize;
        public uint dwTime;
    }

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetLastInputInfo(ref LASTINPUTINFO plii);

    [DllImport("kernel32.dll")]
    public static extern uint GetTickCount();

    public static uint GetIdleMilliseconds()
    {
        LASTINPUTINFO info = new LASTINPUTINFO();
        info.cbSize = (uint)Marshal.SizeOf(typeof(LASTINPUTINFO));
        if (!GetLastInputInfo(ref info))
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return unchecked(GetTickCount() - info.dwTime);
    }

    [DllImport("user32.dll")]
    public static extern IntPtr GetForegroundWindow();

    [DllImport("user32.dll", SetLastError = true)]
    public static extern uint GetWindowThreadProcessId(IntPtr hWnd, out uint processId);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetWindowRect(IntPtr hWnd, out RECT rect);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool GetClientRect(IntPtr hWnd, out RECT rect);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool SetWindowPos(IntPtr hWnd, IntPtr hWndInsertAfter, int x, int y, int cx, int cy, uint flags);

    [DllImport("user32.dll")]
    public static extern bool SetForegroundWindow(IntPtr hWnd);

    [DllImport("user32.dll")]
    public static extern void keybd_event(byte virtualKey, byte scanCode, uint flags, UIntPtr extraInfo);

    [DllImport("user32.dll")]
    public static extern uint MapVirtualKey(uint code, uint mapType);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern bool PrintWindow(IntPtr hWnd, IntPtr hdcBlt, uint flags);

    [DllImport("gdi32.dll")]
    public static extern bool GdiFlush();
}
'@

Add-Type -TypeDefinition $nativeCode -Language CSharp

function Get-InputState {
    [uint32]$idleMilliseconds = [AcuTestNative]::GetIdleMilliseconds()
    [long]$nowTick = [Environment]::TickCount64

    [pscustomobject]@{
        IdleSeconds     = [int][Math]::Floor($idleMilliseconds / 1000.0)
        LastInputTick64 = $nowTick - [long]$idleMilliseconds
    }
}

function Test-UserIdle {
    $inputState = Get-InputState
    [int]$inputState.IdleSeconds
}

function Get-ForegroundProcess {
    $handle = [AcuTestNative]::GetForegroundWindow()
    [uint32]$processId = 0
    if ($handle -ne [IntPtr]::Zero) {
        [void][AcuTestNative]::GetWindowThreadProcessId($handle, [ref]$processId)
    }

    $process = $null
    if ($processId -gt 0) {
        $process = Get-Process -Id $processId -ErrorAction SilentlyContinue
    }

    [pscustomobject]@{
        Handle  = $handle
        Process = $process
        Name    = if ($null -ne $process) { $process.ProcessName } else { 'desconocido' }
    }
}

function Wait-GameWindow {
    param([int]$TimeoutSeconds = 240)

    $watch = [System.Diagnostics.Stopwatch]::StartNew()
    while ($watch.Elapsed.TotalSeconds -lt $TimeoutSeconds) {
        foreach ($process in @(Get-Process -Name 'ACU' -ErrorAction SilentlyContinue)) {
            try {
                $process.Refresh()
                if (-not $process.HasExited -and $process.MainWindowHandle -ne [IntPtr]::Zero) {
                    return $process
                }
            }
            catch {
            }
        }
        Start-Sleep -Seconds 2
    }

    return $null
}

function Move-WindowToDisplay {
    param(
        [IntPtr]$Handle,
        [string]$DisplayName
    )

    $display = [System.Windows.Forms.Screen]::AllScreens |
        Where-Object { $_.DeviceName -eq $DisplayName } |
        Select-Object -First 1
    if ($null -eq $display) {
        Write-Warning "WARN: pantalla no encontrada: $DisplayName"
        return $false
    }

    $windowRect = [AcuTestNative+RECT]::new()
    if (-not [AcuTestNative]::GetWindowRect($Handle, [ref]$windowRect)) {
        Write-Warning 'WARN: no se pudo consultar la ventana para moverla'
        return $false
    }

    $bounds = $display.Bounds
    $coversDisplay = $windowRect.Left -le $bounds.Left -and
        $windowRect.Top -le $bounds.Top -and
        $windowRect.Right -ge $bounds.Right -and
        $windowRect.Bottom -ge $bounds.Bottom
    if ($coversDisplay) {
        return $false
    }

    $swpNoSize = 0x0001
    $swpNoZOrder = 0x0004
    $moved = [AcuTestNative]::SetWindowPos(
        $Handle,
        [IntPtr]::Zero,
        $bounds.Left,
        $bounds.Top,
        0,
        0,
        [uint32]($swpNoSize -bor $swpNoZOrder)
    )
    if (-not $moved) {
        Write-Warning 'WARN: SetWindowPos no pudo mover la ventana'
    }
    return [bool]$moved
}

function Save-WindowCapture {
    param(
        [IntPtr]$Handle,
        [string]$Path
    )

    # PrintWindow returns black for the game's DX swapchain; Windows.Graphics.Capture sees it.
    $wgcPython = Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe'
    if (Test-Path $wgcPython) {
        & $wgcPython -I (Join-Path $PSScriptRoot 'wgc-snap.py') ([int64]$Handle) $Path
        if ($LASTEXITCODE -eq 0) { return $true }
    }

    $windowRect = [AcuTestNative+RECT]::new()
    $hasWindowRect = [AcuTestNative]::GetWindowRect($Handle, [ref]$windowRect)
    if ($hasWindowRect) {
        $width = $windowRect.Right - $windowRect.Left
        $height = $windowRect.Bottom - $windowRect.Top
    }
    else {
        $clientRect = [AcuTestNative+RECT]::new()
        if (-not [AcuTestNative]::GetClientRect($Handle, [ref]$clientRect)) {
            Write-Warning 'WARN: no se pudo consultar el tamaño de la ventana'
            return $false
        }
        $width = $clientRect.Right - $clientRect.Left
        $height = $clientRect.Bottom - $clientRect.Top
    }

    if ($width -le 0 -or $height -le 0) {
        Write-Warning 'WARN: tamaño de ventana no válido para captura'
        return $false
    }

    $bitmap = [System.Drawing.Bitmap]::new(
        $width,
        $height,
        [System.Drawing.Imaging.PixelFormat]::Format32bppArgb
    )
    $graphics = [System.Drawing.Graphics]::FromImage($bitmap)
    $hdc = [IntPtr]::Zero
    try {
        $hdc = $graphics.GetHdc()
        $captured = [AcuTestNative]::PrintWindow($Handle, $hdc, 2)
        [void][AcuTestNative]::GdiFlush()
        if (-not $captured) {
            Write-Warning 'WARN: PrintWindow no pudo capturar la ventana'
            return $false
        }
        $bitmap.Save($Path, [System.Drawing.Imaging.ImageFormat]::Png)
        return $true
    }
    finally {
        if ($hdc -ne [IntPtr]::Zero) {
            $graphics.ReleaseHdc($hdc)
        }
        $graphics.Dispose()
        $bitmap.Dispose()
    }
}

function Send-Key {
    param(
        [IntPtr]$Handle,
        [int]$VirtualKey
    )

    [void][AcuTestNative]::SetForegroundWindow($Handle)
    [long]$sendTick = [Environment]::TickCount64
    # DirectInput ignores scan code 0 and sub-frame presses
    $scan = [byte][AcuTestNative]::MapVirtualKey([uint32]$VirtualKey, 0)
    [AcuTestNative]::keybd_event([byte]$VirtualKey, $scan, [uint32]0, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds 90
    [AcuTestNative]::keybd_event([byte]$VirtualKey, $scan, [uint32]2, [UIntPtr]::Zero)
    $sendTick
}

function ConvertTo-KeySchedule {
    param([string[]]$Entries)

    $events = @(
        # pwsh -File passes "a","b" as one comma-joined string.
        foreach ($entry in ($Entries -split ',' | ForEach-Object Trim | Where-Object { $_ })) {
            if ($entry -notmatch '^(\d+):(\d+)$') {
                throw "Formato de tecla no válido: $entry"
            }
            $atSeconds = [int]$Matches[1]
            $virtualKey = [int]$Matches[2]
            if ($virtualKey -lt 0 -or $virtualKey -gt 255) {
                throw "VK fuera de rango: $entry"
            }
            [pscustomobject]@{
                AtSeconds  = $atSeconds
                VirtualKey = $virtualKey
            }
        }
    )

    return @($events | Sort-Object -Property AtSeconds)
}

function Set-ReshadePreset {
    param(
        [string]$GameDir,
        [string]$Preset
    )

    if ([string]::IsNullOrEmpty($Preset)) {
        return
    }
    if ($Preset.Contains("`r") -or $Preset.Contains("`n")) {
        throw 'El nombre del preset no puede contener saltos de línea'
    }

    $iniPath = Join-Path $GameDir 'ReShade.ini'
    $bytes = [System.IO.File]::ReadAllBytes($iniPath)
    $hasBom = $bytes.Length -ge 3 -and
        $bytes[0] -eq 0xEF -and $bytes[1] -eq 0xBB -and $bytes[2] -eq 0xBF
    $offset = if ($hasBom) { 3 } else { 0 }
    $content = [System.Text.Encoding]::UTF8.GetString($bytes, $offset, $bytes.Length - $offset)
    $regex = [System.Text.RegularExpressions.Regex]::new('(?m)^PresetPath=[^\r\n]*')
    if (-not $regex.IsMatch($content)) {
        throw "No se encontró PresetPath= en $iniPath"
    }

    $replacement = "PresetPath=.\reshade-presets\$Preset".Replace('$', '$$')
    $updated = $regex.Replace($content, $replacement, 1)
    $encoding = [System.Text.UTF8Encoding]::new($true)
    $encoded = $encoding.GetBytes($updated)
    if ($hasBom) {
        $preamble = $encoding.GetPreamble()
        $withBom = [byte[]]::new($preamble.Length + $encoded.Length)
        [Array]::Copy($preamble, 0, $withBom, 0, $preamble.Length)
        [Array]::Copy($encoded, 0, $withBom, $preamble.Length, $encoded.Length)
        $encoded = $withBom
    }
    [System.IO.File]::WriteAllBytes($iniPath, $encoded)
}

function Copy-GameLogs {
    param(
        [string]$GameDir,
        [string]$OutDir,
        [DateTimeOffset]$Started
    )

    $reshadeLog = Join-Path $GameDir 'ReShade.log'
    if (Test-Path -LiteralPath $reshadeLog -PathType Leaf) {
        Copy-Item -LiteralPath $reshadeLog -Destination (Join-Path $OutDir 'ReShade.log') -Force
    }

    $fixesDir = Join-Path $GameDir 'ACUFixes'
    if (-not (Test-Path -LiteralPath $fixesDir -PathType Container)) {
        return
    }

    foreach ($file in Get-ChildItem -LiteralPath $fixesDir -Recurse -File -ErrorAction SilentlyContinue) {
        if ($file.Extension -notin @('.log', '.txt', '.json')) {
            continue
        }
        if ($file.LastWriteTimeUtc -le $Started.UtcDateTime) {
            continue
        }

        $relativePath = [System.IO.Path]::GetRelativePath($fixesDir, $file.FullName)
        $destination = Join-Path (Join-Path $OutDir 'ACUFixes') $relativePath
        $destinationDirectory = [System.IO.Path]::GetDirectoryName($destination)
        New-Item -ItemType Directory -Path $destinationDirectory -Force | Out-Null
        Copy-Item -LiteralPath $file.FullName -Destination $destination -Force
    }
}

function Stop-Game {
    param([System.Diagnostics.Process]$Process)

    $processes = @()
    if ($null -ne $Process) {
        $processes += $Process
    }
    else {
        $processes = @(Get-Process -Name 'ACU' -ErrorAction SilentlyContinue)
    }

    foreach ($gameProcess in $processes) {
        try {
            $gameProcess.Refresh()
            if ($gameProcess.HasExited) {
                continue
            }
            [void]$gameProcess.CloseMainWindow()
            if (-not $gameProcess.WaitForExit(15000)) {
                Stop-Process -Id $gameProcess.Id -Force -ErrorAction SilentlyContinue
            }
        }
        catch {
        }
    }
}

$idleSeconds = Test-UserIdle
if (-not $NoUserGuard -and $idleSeconds -lt $IdleGateSeconds) {
    Write-Output "GATE: usuario activo ($idleSeconds s)"
    exit 2
}

$foreground = Get-ForegroundProcess
$blockedProcesses = @(
    'msedge', 'chrome', 'firefox', 'brave', 'opera', 'vlc', 'mpv',
    'PotPlayerMini64', 'mpc-hc64', 'Discord'
)
$foregroundIsBlocked = -not $NoUserGuard -and -not $AllowBrowserForeground -and $blockedProcesses -contains $foreground.Name
$foregroundCoversDisplay = $false
if (-not $NoUserGuard -and -not $foregroundIsBlocked -and $foreground.Handle -ne [IntPtr]::Zero) {
    $foregroundRect = [AcuTestNative+RECT]::new()
    if ([AcuTestNative]::GetWindowRect($foreground.Handle, [ref]$foregroundRect)) {
        $foregroundScreen = [System.Windows.Forms.Screen]::FromHandle($foreground.Handle)
        $foregroundBounds = $foregroundScreen.Bounds
        $foregroundCoversDisplay = $foregroundRect.Left -le $foregroundBounds.Left -and
            $foregroundRect.Top -le $foregroundBounds.Top -and
            $foregroundRect.Right -ge $foregroundBounds.Right -and
            $foregroundRect.Bottom -ge $foregroundBounds.Bottom
    }
}
if ($foregroundIsBlocked -or $foregroundCoversDisplay) {
    Write-Output "GATE: primer plano = $($foreground.Name)"
    exit 2
}

New-Item -ItemType Directory -Path $OutDir -Force | Out-Null
$OutDir = [System.IO.Path]::GetFullPath($OutDir)
$started = [DateTimeOffset]::Now
$startedString = $started.ToString('o')
$ollamaToggle = Join-Path $env:USERPROFILE '.claude\scripts\ollama-gpu-toggle.ps1'
# The user may have paused Ollama on purpose; only bring it back if this run stopped it.
$ollamaWasRunning = [bool](Get-Process -Name 'ollama', 'ollama app' -ErrorAction SilentlyContinue)
$gameProcess = $null
$result = 'fail'
$exitCode = 4
$crashAtSeconds = $null
$windowMoved = $false
$keysSent = 0
$captures = [System.Collections.Generic.List[string]]::new()
$procCsvPath = Join-Path $OutDir 'proc.csv'

try {
    try {
        & $ollamaToggle pause
        if (-not [string]::IsNullOrEmpty($Preset)) {
            Set-ReshadePreset -GameDir $GameDir -Preset $Preset
        }

        $keyEvents = @(ConvertTo-KeySchedule -Entries $KeySchedule)
        Start-Process -FilePath 'uplay://launch/720/0' | Out-Null
        $gameProcess = Wait-GameWindow -TimeoutSeconds 480
        if ($null -eq $gameProcess) {
            Write-Output 'FAIL: no abrió'
            $result = 'fail'
            $exitCode = 4
        }
        else {
            $windowMoved = Move-WindowToDisplay -Handle $gameProcess.MainWindowHandle -DisplayName $TargetDisplay
            [System.IO.File]::WriteAllText(
                $procCsvPath,
                "seconds,cpuSeconds,workingSetMB$([Environment]::NewLine)",
                [System.Text.UTF8Encoding]::new($false)
            )

            $result = 'ok'
            $exitCode = 0
            $loopStartTick = [Environment]::TickCount64
            $loopWatch = [System.Diagnostics.Stopwatch]::StartNew()
            $nextCapture = $CaptureEvery
            $nextProcSample = 10
            $keyIndex = 0
            $lastSyntheticTick = $null

            while ($loopWatch.Elapsed.TotalSeconds -lt $Seconds) {
                $elapsedSeconds = [int][Math]::Floor($loopWatch.Elapsed.TotalSeconds)

                if ($CaptureEvery -gt 0 -and $elapsedSeconds -ge $nextCapture) {
                    $captureName = "cap-$elapsedSeconds.png"
                    $capturePath = Join-Path $OutDir $captureName
                    try {
                        if (Save-WindowCapture -Handle $gameProcess.MainWindowHandle -Path $capturePath) {
                            $captures.Add($captureName)
                        }
                    }
                    catch {
                        Write-Warning "WARN: captura fallida: $($_.Exception.Message)"
                    }
                    $nextCapture += $CaptureEvery
                }

                while ($keyIndex -lt $keyEvents.Count -and $keyEvents[$keyIndex].AtSeconds -le $elapsedSeconds) {
                    $lastSyntheticTick = Send-Key -Handle $gameProcess.MainWindowHandle -VirtualKey $keyEvents[$keyIndex].VirtualKey
                    $keysSent++
                    $keyIndex++
                }

                $inputState = Get-InputState
                if (-not $NoUserGuard -and $inputState.LastInputTick64 -gt $loopStartTick) {
                    $inputFollowsSynthetic = $null -ne $lastSyntheticTick -and
                        $inputState.LastInputTick64 -ge $lastSyntheticTick -and
                        $inputState.LastInputTick64 -le ($lastSyntheticTick + 1500)
                    if (-not $inputFollowsSynthetic) {
                        Write-Output 'ABORT: usuario volvió'
                        $result = 'abort'
                        $exitCode = 3
                        break
                    }
                }

                $gameProcess.Refresh()
                if ($gameProcess.HasExited) {
                    Write-Output "CRASH: ACU terminó en s=$elapsedSeconds"
                    $result = 'crash'
                    $exitCode = 1
                    $crashAtSeconds = $elapsedSeconds
                    break
                }

                if ($elapsedSeconds -ge $nextProcSample) {
                    try {
                        $cpuSeconds = $gameProcess.TotalProcessorTime.TotalSeconds
                        $workingSetMB = $gameProcess.WorkingSet64 / 1MB
                        $cpuText = $cpuSeconds.ToString('F2', [System.Globalization.CultureInfo]::InvariantCulture)
                        $workingSetText = $workingSetMB.ToString('F2', [System.Globalization.CultureInfo]::InvariantCulture)
                        $csvLine = "{0},{1},{2}{3}" -f $elapsedSeconds, $cpuText, $workingSetText, [Environment]::NewLine
                        [System.IO.File]::AppendAllText(
                            $procCsvPath,
                            $csvLine,
                            [System.Text.UTF8Encoding]::new($false)
                        )
                    }
                    catch {
                        Write-Output "WARN: no se pudo anotar proc.csv: $($_.Exception.Message)"
                    }
                    $nextProcSample += 10
                }

                Start-Sleep -Milliseconds 250
            }
        }
    }
    catch {
        Write-Output "FAIL: $($_.Exception.Message)"
        $result = 'fail'
        $exitCode = 4
    }

    try {
        Copy-GameLogs -GameDir $GameDir -OutDir $OutDir -Started $started
    }
    catch {
        Write-Output "WARN: no se pudieron copiar todos los logs: $($_.Exception.Message)"
        if ($result -eq 'ok') {
            $result = 'fail'
            $exitCode = 4
        }
    }

    try {
        Stop-Game -Process $gameProcess
    }
    catch {
        Write-Output "WARN: no se pudo cerrar ACU: $($_.Exception.Message)"
        if ($result -eq 'ok') {
            $result = 'fail'
            $exitCode = 4
        }
    }
}
finally {
    try {
        if ($ollamaWasRunning) { & $ollamaToggle resume }
    }
    catch {
        Write-Output "WARN: no se pudo reanudar Ollama: $($_.Exception.Message)"
        if ($result -eq 'ok') {
            $result = 'fail'
            $exitCode = 4
        }
    }
}

$ended = [DateTimeOffset]::Now
$summary = [pscustomobject]@{
    started         = $startedString
    ended           = $ended.ToString('o')
    result          = $result
    captures        = @($captures.ToArray())
    crashAtSeconds  = $crashAtSeconds
    windowMoved     = [bool]$windowMoved
    keysSent        = $keysSent
}
$summaryJson = $summary | ConvertTo-Json -Depth 5
[System.IO.File]::WriteAllText(
    (Join-Path $OutDir 'summary.json'),
    $summaryJson,
    [System.Text.UTF8Encoding]::new($false)
)
Write-Output $OutDir
exit $exitCode