#include "BorderlessWindow.h"

#include <thread>
#include <chrono>

namespace
{
struct WindowSearchState
{
    DWORD processId;
    HWND window;
};

static BOOL CALLBACK FindWindowCallback(HWND window, LPARAM parameter)
{
    auto* state = reinterpret_cast<WindowSearchState*>(parameter);
    DWORD windowProcessId = 0;
    GetWindowThreadProcessId(window, &windowProcessId);
    if (windowProcessId != state->processId || !IsWindowVisible(window) || GetWindow(window, GW_OWNER) != nullptr)
    {
        return TRUE;
    }

    RECT clientRect{};
    if (!GetClientRect(window, &clientRect) || clientRect.right - clientRect.left < 1280 || clientRect.bottom - clientRect.top < 720)
    {
        return TRUE;
    }

    state->window = window;
    return FALSE;
}
}

LONG BorderlessStyle(LONG style)
{
    return (style & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) | WS_POPUP;
}

bool HasWindowFrame(LONG style)
{
    return (style & WS_CAPTION) == WS_CAPTION;
}

bool MakeBorderless(HWND window)
{
    const LONG style = GetWindowLongW(window, GWL_STYLE);
    if (!HasWindowFrame(style))
    {
        return false;
    }

    SetWindowLongW(window, GWL_STYLE, BorderlessStyle(style));
    const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
    MONITORINFO monitorInfo{};
    monitorInfo.cbSize = sizeof(monitorInfo);
    GetMonitorInfoW(monitor, &monitorInfo);
    const RECT& rect = monitorInfo.rcMonitor;
    SetWindowPos(window, nullptr, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
        SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
    return true;
}

HWND FindGameWindow(DWORD processId)
{
    WindowSearchState state{processId, nullptr};
    EnumWindows(&FindWindowCallback, reinterpret_cast<LPARAM>(&state));
    return state.window;
}

void StartBorderlessWatcher()
{
    std::thread([]
    {
        for (;;)
        {
            const HWND window = FindGameWindow(GetCurrentProcessId());
            if (window)
            {
                MakeBorderless(window);
            }
            // ponytail: 500 ms polling, hook WM_STYLECHANGED if it ever matters
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
    }).detach();
}