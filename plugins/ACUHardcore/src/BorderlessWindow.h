#pragma once
#include <windows.h>

LONG BorderlessStyle(LONG style);
bool HasWindowFrame(LONG style);
bool MakeBorderless(HWND window);
HWND FindGameWindow(DWORD processId);
void StartBorderlessWatcher();