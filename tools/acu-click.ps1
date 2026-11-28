param([double]$X, [double]$Y, [string]$Snap = '', [int]$ThumbWidth = 1280, [int]$Wheel = 0)
Add-Type @"
using System; using System.Runtime.InteropServices;
public static class C { [StructLayout(LayoutKind.Sequential)] public struct RECT { public int L,T,R,B; }
 [DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
 [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr h);
 [DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y);
 [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
 [DllImport("user32.dll")] public static extern void mouse_event(uint f, int dx, int dy, uint d, UIntPtr e); }
"@
[void][C]::SetProcessDPIAware()
$p = Get-Process ACU -ErrorAction Stop | Select-Object -First 1
$r = New-Object C+RECT; [void][C]::GetWindowRect($p.MainWindowHandle, [ref]$r)
$scale = ($r.R - $r.L) / $ThumbWidth
$sx = [int]($r.L + $X * $scale); $sy = [int]($r.T + $Y * $scale)
[void][C]::SetForegroundWindow($p.MainWindowHandle)
Start-Sleep -Milliseconds 120
[void][C]::SetCursorPos($sx, $sy); Start-Sleep -Milliseconds 120
if ($Wheel -ne 0) { for ($i = 0; $i -lt [Math]::Abs($Wheel); $i++) { [C]::mouse_event(0x0800, 0, 0, $(if ($Wheel -gt 0) { [uint32]4294967176 } else { [uint32]120 }), [UIntPtr]::Zero); Start-Sleep -Milliseconds 60 } }
else { [C]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 80; [C]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
Start-Sleep -Milliseconds 500
"click screen=($sx,$sy) rect=($($r.L),$($r.T))-($($r.R),$($r.B))"
if ($Snap) {
    & (Join-Path $env:LOCALAPPDATA 'acu-modding\venv\Scripts\python.exe') -I 'C:\personal\acu-modding\tools\wgc-snap.py' ($p.MainWindowHandle.ToInt64()) $Snap
    & python -c "from PIL import Image; import sys; im=Image.open(sys.argv[1]); print(im.size); im.thumbnail((1280,1280)); im.save(sys.argv[1].replace('.png','-s.png'))" $Snap
}
