#include "pch.h"

#include "MouseProbe.h"

#include "PluginRuntime.h"
#include "UpscaleMath.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#include "ACU/InputContainer.h"
#include "Common_Plugins/ACU_InputUtils.h"
#include "Common_Plugins/Common_PluginSide.h"

namespace
{
constexpr size_t kLineBudget = 600;
constexpr size_t kBlockStart = 0x21FF0;
constexpr size_t kBlockEnd = 0x222E0;
constexpr size_t kBlockBytes = kBlockEnd - kBlockStart;
constexpr size_t kUnknownOffset = 0x222D8;
constexpr size_t kMaxChanges = 16;
constexpr size_t kCodeBytesPerLine = 32;
constexpr uintptr_t kCodeRanges[][2] = {{0x14273B3F0, 0x200}, {0x14273BDB0, 0x90}};

size_t g_linesLeft = kLineBudget;
bool g_spentLogged = false;
bool g_enabledChecked = false;
bool g_enabled = false;
bool g_codeLogged = false;
HWND g_window = nullptr;
uint64_t g_frame = 0;
bool g_havePrevious = false;
POINT g_lastScreen{};
std::array<uint8_t, 5> g_lastButtons{};
std::array<uint8_t, kBlockBytes> g_previous{};

bool IsTriggerPresent()
{
    std::error_code error;
    return std::filesystem::exists(AbsolutePathInThisDLLDirectory("ACUUpscale-mouseprobe.txt"), error);
}

bool IsEnabled()
{
    if (!g_enabledChecked)
    {
        g_enabledChecked = true;
        g_enabled = IsTriggerPresent();
    }
    return g_enabled;
}

void LogProbeLine(const std::string& line)
{
    if (g_linesLeft == 0)
    {
        if (!g_spentLogged)
        {
            g_spentLogged = true;
            Log("mouseprobe budget spent");
        }
        return;
    }
    --g_linesLeft;
    Log(line);
}

bool IsRangeReadable(uintptr_t address, size_t size)
{
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(reinterpret_cast<const void*>(address), &info, sizeof(info)) == 0)
    {
        return false;
    }
    if (info.State != MEM_COMMIT)
    {
        return false;
    }
    if ((info.Protect & PAGE_GUARD) != 0)
    {
        return false;
    }
    if ((info.Protect & 0xFF) == PAGE_NOACCESS)
    {
        return false;
    }
    const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(info.BaseAddress) + info.RegionSize;
    return regionEnd >= address + size;
}

std::string HexAddress(uintptr_t address)
{
    char text[32] = {};
    std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(address));
    return text;
}

std::string HexBytes(const uint8_t* data, size_t bytes)
{
    std::string text;
    text.reserve(bytes * 2);
    char pair[3] = {};
    for (size_t i = 0; i < bytes; ++i)
    {
        std::snprintf(pair, sizeof(pair), "%02x", data[i]);
        text += pair;
    }
    return text;
}

void DumpCodeRange(uintptr_t base, size_t size)
{
    if (!IsRangeReadable(base, size))
    {
        LogProbeLine("mouseprobe code " + HexAddress(base) + " unreadable");
        return;
    }
    for (size_t offset = 0; offset < size; offset += kCodeBytesPerLine)
    {
        const size_t lineBytes = std::min(kCodeBytesPerLine, size - offset);
        const uint8_t* line = reinterpret_cast<const uint8_t*>(base) + offset;
        LogProbeLine("mouseprobe code " + HexAddress(base + offset) + " " + HexBytes(line, lineBytes));
    }
}

void DumpCode()
{
    for (const auto& [base, size] : kCodeRanges)
    {
        DumpCodeRange(base, size);
    }
}

void ResolveWindow()
{
    if (g_window != nullptr)
    {
        return;
    }
    IDXGISwapChain* swapchain = GameSwapchain();
    if (swapchain == nullptr)
    {
        return;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (SUCCEEDED(swapchain->GetDesc(&desc)))
    {
        g_window = desc.OutputWindow;
    }
}

POINT ScreenCursor()
{
    POINT point{};
    GetCursorPos(&point);
    return point;
}

POINT ClientCursor(HWND window, POINT screen)
{
    POINT client = screen;
    if (window != nullptr)
    {
        ScreenToClient(window, &client);
    }
    return client;
}

SIZE ClientSize(HWND window)
{
    SIZE size{};
    if (window != nullptr)
    {
        RECT rect{};
        if (GetClientRect(window, &rect) != 0)
        {
            size.cx = rect.right - rect.left;
            size.cy = rect.bottom - rect.top;
        }
    }
    return size;
}

bool ReadViewport(D3D11_VIEWPORT& viewport)
{
    ID3D11DeviceContext* context = GetImmediateContext();
    if (context == nullptr)
    {
        return false;
    }
    UINT count = 1;
    context->RSGetViewports(&count, &viewport);
    context->Release();
    return count > 0;
}

std::array<uint8_t, kBlockBytes> ReadBlock(const InputContainerBig* container)
{
    std::array<uint8_t, kBlockBytes> block{};
    std::memcpy(block.data(), reinterpret_cast<const uint8_t*>(container) + kBlockStart, block.size());
    return block;
}

std::array<int32_t, 2> ReadUnknown(const InputContainerBig* container)
{
    std::array<int32_t, 2> values{};
    std::memcpy(values.data(), reinterpret_cast<const uint8_t*>(container) + kUnknownOffset,
        values.size() * sizeof(int32_t));
    return values;
}

std::string FormatButtons(const uint8_t* buttons)
{
    char text[11] = {};
    std::snprintf(text, sizeof(text), "%02x%02x%02x%02x%02x", buttons[0], buttons[1], buttons[2], buttons[3], buttons[4]);
    return text;
}

std::string FormatChanges(const std::vector<WordChange>& changes)
{
    std::ostringstream text;
    text << std::fixed << std::setprecision(3) << "[";
    bool first = true;
    for (const WordChange& change : changes)
    {
        text << (first ? "" : " ") << "0x" << std::hex << (kBlockStart + change.offset) << std::dec << ":"
             << change.asInt << "/" << change.asFloat;
        first = false;
    }
    text << "]";
    return text.str();
}

struct FrameSample
{
    POINT screen{};
    POINT client{};
    SIZE rect{};
    bool haveViewport = false;
    D3D11_VIEWPORT viewport{};
    uint32_t letterboxWidth = 0;
    uint32_t letterboxHeight = 0;
    std::array<int32_t, 2> unknown{};
    std::array<uint8_t, 5> buttons{};
    std::vector<WordChange> changes;
};

std::string FormatLine(const FrameSample& sample)
{
    std::ostringstream line;
    line << "mouseprobe f=" << g_frame << " os=" << sample.screen.x << "," << sample.screen.y << " client="
         << sample.client.x << "," << sample.client.y << " rect=" << sample.rect.cx << "x" << sample.rect.cy << " vp=";
    line << std::fixed << std::setprecision(3);
    if (sample.haveViewport)
    {
        line << sample.viewport.TopLeftX << "," << sample.viewport.TopLeftY << "," << sample.viewport.Width << ","
             << sample.viewport.Height;
    }
    else
    {
        line << "none";
    }
    line << " lb=" << sample.letterboxWidth << "x" << sample.letterboxHeight << " d8=" << sample.unknown[0] << ","
         << sample.unknown[1] << " btn=" << FormatButtons(sample.buttons.data()) << " ch="
         << FormatChanges(sample.changes);
    return line.str();
}
}

namespace MouseProbe
{
void Tick()
{
    if (!IsEnabled())
    {
        return;
    }
    if (!g_codeLogged)
    {
        g_codeLogged = true;
        DumpCode();
    }
    ResolveWindow();
    ++g_frame;
    FrameSample sample{};
    sample.screen = ScreenCursor();
    sample.client = ClientCursor(g_window, sample.screen);
    sample.rect = ClientSize(g_window);
    sample.haveViewport = ReadViewport(sample.viewport);
    InputContainerBig* container = ACU::Input::Get_InputContainerBig();
    if (container == nullptr)
    {
        return;
    }
    const std::array<uint8_t, kBlockBytes> block = ReadBlock(container);
    std::memcpy(sample.buttons.data(), container->mouseState.mouseButtonStates, sample.buttons.size());
    sample.letterboxWidth = container->displayWithoutLetterBoxWidth;
    sample.letterboxHeight = container->displayWithoutLetterBoxHeight;
    sample.unknown = ReadUnknown(container);
    const bool moved = g_havePrevious && (sample.screen.x != g_lastScreen.x || sample.screen.y != g_lastScreen.y);
    const bool buttonsChanged =
        g_havePrevious && std::memcmp(g_lastButtons.data(), sample.buttons.data(), sample.buttons.size()) != 0;
    const bool firstFrame = !g_havePrevious;
    if (g_havePrevious)
    {
        sample.changes = ChangedWords(g_previous.data(), block.data(), block.size(), kMaxChanges);
    }
    g_previous = block;
    g_lastScreen = sample.screen;
    g_lastButtons = sample.buttons;
    g_havePrevious = true;
    if (!firstFrame && !moved && !buttonsChanged)
    {
        return;
    }
    LogProbeLine(FormatLine(sample));
}
}
