param([string]$Keys, [int]$HoldMs = 90, [int]$GapMs = 450, [string]$Snap = '')
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class K {
 [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
 [DllImport("user32.dll")] public static extern uint MapVirtualKey(uint code, uint mapType);
 [DllImport("user32.dll")] public static extern void keybd_event(byte vk, byte scan, uint flags, UIntPtr extra);
 [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int dx, int dy, uint data, UIntPtr extra);
 [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); }
"@
$names = @{ SPACE=0x20; ENTER=0x0D; ESC=0x1B; UP=0x26; DOWN=0x28; LEFT=0x25; RIGHT=0x27; INSERT=0x2D; HOME=0x24; SCROLL=0x91; F13=0x7C; F14=0x7D; F15=0x7E; F16=0x7F; F17=0x80; F18=0x81; F19=0x82; F20=0x83; F21=0x84; F22=0x85; F23=0x86; F24=0x87; TAB=0x09; E=0x45; Q=0x51; W=0x57; A=0x41; S=0x53; D=0x44; F=0x46; V=0x56; BACK=0x08 }
$extended = @(0x26,0x28,0x25,0x27,0x2D,0x24)
$p = Get-Process ACU -ErrorAction Stop | Select-Object -First 1
[void][K]::SetForegroundWindow($p.MainWindowHandle)
Start-Sleep -Milliseconds 150
foreach ($k in ($Keys -split ',' | ForEach-Object Trim | Where-Object { $_ })) {
    if ($k -match '^WAIT(\d+)$') { Start-Sleep -Milliseconds ([int]$Matches[1]); continue }
    # Never type into another window: stop as soon as ACU loses the foreground.
    if ([K]::GetForegroundWindow() -ne $p.MainWindowHandle) { 'acu-keys: ACU is not in the foreground, stopping'; break }
    if ($k -match '^PAN(-?\d+)\*(\d+)$') {
        $steps = [math]::Max(1, [int]$Matches[2] / 10)
        for ($i = 0; $i -lt $steps -and [K]::GetForegroundWindow() -eq $p.MainWindowHandle; $i++) { [K]::mouse_event(1, [int]([int]$Matches[1] / $steps), 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 10 }
        continue
    }
    $hold = $HoldMs
    if ($k -match '^(\w+)\*(\d+)$') { $k = $Matches[1]; $hold = [int]$Matches[2] }
    # Eagle vision sits on the middle mouse button by default, so it needs mouse_event, not a virtual key.
    if ($k.ToUpper() -eq 'MID') {
        [K]::mouse_event(0x20, 0, 0, 0, [UIntPtr]::Zero)
        Start-Sleep -Milliseconds $hold
        [K]::mouse_event(0x40, 0, 0, 0, [UIntPtr]::Zero)
        Start-Sleep -Milliseconds $GapMs
        continue
    }
    $vk = [byte]$names[$k.ToUpper()]
    $scan = [byte][K]::MapVirtualKey($vk, 0)
    $ext = if ($extended -contains $vk) { 1 } else { 0 }
    [K]::keybd_event($vk, $scan, [uint32]$ext, [UIntPtr]::Zero)
    Start-Sleep -Milliseconds $hold
    [K]::keybd_event($vk, $scan, [uint32](2 -bor $ext), [UIntPtr]::Zero)
    Start-Sleep -Milliseconds $GapMs
}
if ($Snap) {
    & (Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe') -I 'C:\personal\acu-modding\tools\wgc-snap.py' ($p.MainWindowHandle.ToInt64()) $Snap
    & python -c "from PIL import Image; import sys; im=Image.open(sys.argv[1]); im.thumbnail((1280,1280)); im.save(sys.argv[1].replace('.png','-s.png'))" $Snap
}
