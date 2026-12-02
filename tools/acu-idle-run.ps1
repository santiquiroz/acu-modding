# Waits until the PC is idle (no input for 185 s, ACU closed, no fullscreen window in front) and runs one game job.
param([string]$Job, [int]$Hours = 14)
Add-Type @'
using System; using System.Runtime.InteropServices;
public static class IdleR { [StructLayout(LayoutKind.Sequential)] struct LII { public uint cbSize; public uint dwTime; }
[StructLayout(LayoutKind.Sequential)] public struct RECT { public int L, T, R, B; }
[StructLayout(LayoutKind.Sequential)] public struct MI { public int cbSize; public RECT rcMonitor; public RECT rcWork; public uint dwFlags; }
[DllImport("user32.dll")] static extern bool GetLastInputInfo(ref LII p);
[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
[DllImport("user32.dll")] public static extern IntPtr GetShellWindow();
[DllImport("user32.dll")] public static extern bool GetWindowRect(IntPtr h, out RECT r);
[DllImport("user32.dll")] public static extern IntPtr MonitorFromWindow(IntPtr h, uint f);
[DllImport("user32.dll")] public static extern bool GetMonitorInfo(IntPtr m, ref MI i);
[DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
public static uint Ms() { var l = new LII(); l.cbSize = (uint)Marshal.SizeOf(l); GetLastInputInfo(ref l); return (uint)Environment.TickCount - l.dwTime; }
public static bool ForegroundIsFullscreen() {
  var h = GetForegroundWindow(); if (h == IntPtr.Zero || h == GetShellWindow()) return false;
  RECT r; if (!GetWindowRect(h, out r)) return false;
  var i = new MI(); i.cbSize = Marshal.SizeOf(i); if (!GetMonitorInfo(MonitorFromWindow(h, 2), ref i)) return false;
  return r.L <= i.rcMonitor.L && r.T <= i.rcMonitor.T && r.R >= i.rcMonitor.R && r.B >= i.rcMonitor.B; } }
'@
[void][IdleR]::SetProcessDPIAware()
function Test-Idle { [IdleR]::Ms() -ge 185000 -and -not (Get-Process ACU -ErrorAction SilentlyContinue) -and -not [IdleR]::ForegroundIsFullscreen() }

$deadline = (Get-Date).AddHours($Hours)
"$(Get-Date -Format HH:mm:ss) waiting for idle to run $Job"
while ((Get-Date) -lt $deadline -and -not (Test-Idle)) { Start-Sleep -Seconds 30 }
if (-not (Test-Idle)) { "$(Get-Date -Format HH:mm:ss) gave up: never idle"; exit 3 }
"$(Get-Date -Format HH:mm:ss) idle, running"
& pwsh -NoProfile -File $Job 2>&1 | ForEach-Object { "$(Get-Date -Format HH:mm:ss) $_" }
"$(Get-Date -Format HH:mm:ss) job exit $LASTEXITCODE"
