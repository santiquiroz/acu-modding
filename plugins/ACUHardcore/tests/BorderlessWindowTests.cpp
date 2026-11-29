#include <windows.h>

#include <cstdio>

#include "../src/BorderlessWindow.h"

namespace
{
int Fail(const char* message)
{
    std::printf("FAIL %s\n", message);
    return 1;
}

int FailWindow(HWND window, const char* message)
{
    DestroyWindow(window);
    return Fail(message);
}
}

int main()
{
    const LONG borderlessStyle = BorderlessStyle(WS_OVERLAPPEDWINDOW | WS_VISIBLE);
    if ((borderlessStyle & WS_POPUP) != WS_POPUP || (borderlessStyle & WS_VISIBLE) != WS_VISIBLE ||
        (borderlessStyle & (WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) != 0)
    {
        return Fail("BorderlessStyle");
    }

    if (!HasWindowFrame(WS_OVERLAPPEDWINDOW) || HasWindowFrame(WS_POPUP | WS_VISIBLE) ||
        HasWindowFrame(static_cast<LONG>(-1811939328L)) || !HasWindowFrame(0x14CA0000))
    {
        return Fail("HasWindowFrame");
    }

    const wchar_t* className = L"ACUHardcoreBorderlessWindowTests";
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = DefWindowProcW;
    windowClass.hInstance = GetModuleHandleW(nullptr);
    windowClass.lpszClassName = className;
    if (RegisterClassW(&windowClass) == 0)
    {
        return Fail("RegisterClassW");
    }

    HWND window = CreateWindowExW(0, className, L"", WS_OVERLAPPEDWINDOW, 100, 100, 800, 600,
        nullptr, nullptr, windowClass.hInstance, nullptr);
    if (!window)
    {
        return Fail("CreateWindowExW");
    }

    if (FindGameWindow(GetCurrentProcessId()) != nullptr)
    {
        return FailWindow(window, "FindGameWindow should ignore a hidden window");
    }
    if (!MakeBorderless(window))
    {
        return FailWindow(window, "MakeBorderless");
    }
    if (HasWindowFrame(GetWindowLongW(window, GWL_STYLE)))
    {
        return FailWindow(window, "window still has a frame");
    }

    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    if (!GetMonitorInfoW(monitor, &monitorInfo))
    {
        return FailWindow(window, "GetMonitorInfoW");
    }
    RECT windowRect{};
    if (!GetWindowRect(window, &windowRect))
    {
        return FailWindow(window, "GetWindowRect");
    }
    const RECT& monitorRect = monitorInfo.rcMonitor;
    if (windowRect.left != monitorRect.left || windowRect.top != monitorRect.top ||
        windowRect.right != monitorRect.right || windowRect.bottom != monitorRect.bottom)
    {
        return FailWindow(window, "window does not match monitor bounds");
    }
    if (MakeBorderless(window))
    {
        return FailWindow(window, "MakeBorderless should be a no-op without a frame");
    }

    DestroyWindow(window);
    std::printf("OK borderless-window\n");
    return 0;
}