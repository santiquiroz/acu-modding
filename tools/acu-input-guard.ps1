param(
    [Parameter(Mandatory)][string]$FlagFile,
    [string]$StopFile = '',
    [double]$MaxMinutes = 120,
    [switch]$CloseAcu,
    [switch]$SelfTest
)

$ErrorActionPreference = 'Stop'

Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class AcuInputGuardNative
{
    public const int WH_KEYBOARD_LL = 13;
    public const int WH_MOUSE_LL = 14;
    public const int WM_QUIT = 0x0012;
    public const int PM_REMOVE = 0x0001;
    public const uint QS_ALLINPUT = 0x04FF;
    public const uint MSG_WAIT_TIMEOUT = 0x00000200;
    public const uint LLMHF_INJECTED = 0x01;
    public const uint LLKHF_INJECTED = 0x10;

    [StructLayout(LayoutKind.Sequential)]
    public struct POINT { public int x; public int y; }

    [StructLayout(LayoutKind.Sequential)]
    public struct KBDLLHOOKSTRUCT
    {
        public uint vkCode;
        public uint scanCode;
        public uint flags;
        public uint time;
        public UIntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MSLLHOOKSTRUCT
    {
        public POINT pt;
        public uint mouseData;
        public uint flags;
        public uint time;
        public UIntPtr dwExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    public struct MSG
    {
        public IntPtr hwnd;
        public uint message;
        public UIntPtr wParam;
        public UIntPtr lParam;
        public uint time;
        public POINT pt;
    }

    public delegate IntPtr HookProc(int nCode, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", SetLastError = true)]
    public static extern IntPtr SetWindowsHookEx(int idHook, HookProc lpfn, IntPtr hMod, uint dwThreadId);

    [DllImport("user32.dll", SetLastError = true)]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool UnhookWindowsHookEx(IntPtr hhk);

    [DllImport("user32.dll")]
    public static extern IntPtr CallNextHookEx(IntPtr hhk, int nCode, IntPtr wParam, IntPtr lParam);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    public static extern IntPtr GetModuleHandle(string lpModuleName);

    [DllImport("user32.dll")]
    public static extern uint MsgWaitForMultipleObjects(uint nCount, IntPtr[] pHandles, bool bWaitAll, uint dwMilliseconds, uint dwWakeMask);

    [DllImport("user32.dll")]
    [return: MarshalAs(UnmanagedType.Bool)]
    public static extern bool PeekMessage(out MSG lpMsg, IntPtr hWnd, uint wMsgFilterMin, uint wMsgFilterMax, uint wRemoveMsg);

    [DllImport("user32.dll")]
    public static extern bool TranslateMessage(ref MSG lpMsg);

    [DllImport("user32.dll")]
    public static extern IntPtr DispatchMessage(ref MSG lpMsg);

    [DllImport("user32.dll")]
    public static extern void keybd_event(byte bVk, byte bScan, uint dwFlags, UIntPtr dwExtraInfo);

    [DllImport("user32.dll")]
    public static extern void mouse_event(uint dwFlags, int dx, int dy, uint dwData, UIntPtr dwExtraInfo);

    private static HookProc keyboardProc;
    private static HookProc mouseProc;
    private static IntPtr keyboardHook;
    private static IntPtr mouseHook;
    private static volatile bool realSeen;
    private static string resultKind;
    private static string resultWParam;
    private static int realWParam;
    public static bool SelfTestMode;

    private static IntPtr KeyboardCallback(int nCode, IntPtr wParam, IntPtr lParam)
    {
        if (nCode >= 0)
        {
            KBDLLHOOKSTRUCT data = (KBDLLHOOKSTRUCT)Marshal.PtrToStructure(lParam, typeof(KBDLLHOOKSTRUCT));
            if ((data.flags & LLKHF_INJECTED) == 0)
            {
                realSeen = true;
                resultKind = "keyboard";
                realWParam = wParam.ToInt32();
                resultWParam = realWParam.ToString();
            }
        }
        return CallNextHookEx(keyboardHook, nCode, wParam, lParam);
    }

    private static IntPtr MouseCallback(int nCode, IntPtr wParam, IntPtr lParam)
    {
        if (nCode >= 0)
        {
            MSLLHOOKSTRUCT data = (MSLLHOOKSTRUCT)Marshal.PtrToStructure(lParam, typeof(MSLLHOOKSTRUCT));
            if ((data.flags & LLMHF_INJECTED) == 0)
            {
                realSeen = true;
                resultKind = "mouse";
                realWParam = wParam.ToInt32();
                resultWParam = realWParam.ToString();
            }
        }
        return CallNextHookEx(mouseHook, nCode, wParam, lParam);
    }

    public static string Run(string stopFile, long deadlineUnixMs)
    {
        realSeen = false;
        resultKind = null;
        resultWParam = null;
        keyboardProc = KeyboardCallback;
        mouseProc = MouseCallback;
        IntPtr module = GetModuleHandle(null);
        try
        {
            keyboardHook = SetWindowsHookEx(WH_KEYBOARD_LL, keyboardProc, module, 0);
            if (keyboardHook == IntPtr.Zero)
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "Unable to install keyboard hook");
            mouseHook = SetWindowsHookEx(WH_MOUSE_LL, mouseProc, module, 0);
            if (mouseHook == IntPtr.Zero)
                throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error(), "Unable to install mouse hook");

            if (SelfTestMode)
            {
                keybd_event(0x87, 0, 0, UIntPtr.Zero);
                keybd_event(0x87, 0, 0x2, UIntPtr.Zero);
                mouse_event(0x1, 1, 0, 0, UIntPtr.Zero);
                mouse_event(0x1, -1, 0, 0, UIntPtr.Zero);
            }

            while (true)
            {
                uint wait = MsgWaitForMultipleObjects(0, null, false, 200, QS_ALLINPUT);
                MSG msg;
                while (PeekMessage(out msg, IntPtr.Zero, 0, 0, PM_REMOVE))
                {
                    TranslateMessage(ref msg);
                    DispatchMessage(ref msg);
                }

                if (realSeen)
                    return resultKind + " " + resultWParam;

                if (!string.IsNullOrEmpty(stopFile) && System.IO.File.Exists(stopFile))
                    return null;

                long now = DateTimeOffset.UtcNow.ToUnixTimeMilliseconds();
                if (now >= deadlineUnixMs)
                    return null;
            }
        }
        finally
        {
            if (keyboardHook != IntPtr.Zero) UnhookWindowsHookEx(keyboardHook);
            if (mouseHook != IntPtr.Zero) UnhookWindowsHookEx(mouseHook);
        }
    }
}
'@

Set-StrictMode -Version Latest

$deadlineUnixMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() + [long]([double]$MaxMinutes * 60000)

Write-Host "guard: watching (flag $FlagFile)"

if ($SelfTest) {
    [AcuInputGuardNative]::SelfTestMode = $true
    $selfDeadline = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() + 2000
    $result = [AcuInputGuardNative]::Run('', $selfDeadline)
    if ($null -eq $result) {
        Write-Host 'selftest: injected input ignored'
        exit 0
    }
    Write-Host "selftest: FAIL $result"
    exit 1
}

$result = [AcuInputGuardNative]::Run($StopFile, $deadlineUnixMs)
if ($null -ne $result) {
    $parts = $result.Split(' ')
    $kind = $parts[0]
    $wParam = $parts[1]
    $unixMs = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds()
    [IO.File]::WriteAllText($FlagFile, "$unixMs $kind $wParam")

    if ($CloseAcu) {
        foreach ($process in [Diagnostics.Process]::GetProcessesByName('ACU')) {
            try {
                $acuPid = $process.Id
                [void]$process.CloseMainWindow()
                if (-not $process.WaitForExit(30000)) {
                    Stop-Process -Id $acuPid -Force
                }
            }
            finally {
                $process.Dispose()
            }
        }
    }
    Write-Host "guard: real input $kind $wParam"
}
else {
    Write-Host 'guard: stopped'
}
