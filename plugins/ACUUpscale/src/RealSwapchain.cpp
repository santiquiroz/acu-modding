#include "pch.h"

#include "RealSwapchain.h"

#include "InnerPointer.h"
#include "PluginRuntime.h"

#include <dxgi.h>
#include <psapi.h>

#include <array>
#include <atomic>
#include <sstream>

#pragma comment(lib, "psapi.lib")

namespace
{
constexpr size_t kPresentSlot = 8;
constexpr size_t kInnerFieldCount = 32;
constexpr size_t kVtableProbeSlots = 16;
constexpr uint64_t kLogEveryPresents = 600;

std::atomic<RealSwapchain::PresentHandler> g_handler{nullptr};
void* g_originalPresent = nullptr;
IDXGISwapChain* g_real = nullptr;
bool g_hooked = false;
bool g_loggedFound = false;
bool g_loggedNotFound = false;
uint64_t g_presentCalls = 0;

struct ModuleRange
{
    uintptr_t base = 0;
    uintptr_t end = 0;
};

HMODULE SystemDxgi()
{
    wchar_t systemDir[MAX_PATH]{};
    if (GetSystemDirectoryW(systemDir, MAX_PATH) == 0)
    {
        return nullptr;
    }
    return GetModuleHandleW((std::wstring(systemDir) + L"\\dxgi.dll").c_str());
}

ModuleRange RealModuleRange()
{
    ModuleRange range;
    HMODULE dxgi = SystemDxgi();
    if (!dxgi)
    {
        return range;
    }
    MODULEINFO info{};
    if (!GetModuleInformation(GetCurrentProcess(), dxgi, &info, sizeof(info)))
    {
        return range;
    }
    range.base = reinterpret_cast<uintptr_t>(info.lpBaseOfDll);
    range.end = range.base + static_cast<uintptr_t>(info.SizeOfImage);
    return range;
}

bool InRange(uintptr_t address, const ModuleRange& range)
{
    return range.base != 0 && address >= range.base && address < range.end;
}

bool IsReadable(const void* address, size_t size)
{
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(address, &info, sizeof(info)) == 0)
    {
        return false;
    }
    if (info.State != MEM_COMMIT || (info.Protect & PAGE_NOACCESS) || (info.Protect & PAGE_GUARD))
    {
        return false;
    }
    const uintptr_t base = reinterpret_cast<uintptr_t>(info.BaseAddress);
    const uintptr_t want = reinterpret_cast<uintptr_t>(address);
    return want + size <= base + info.RegionSize;
}

std::string Hex(uintptr_t value)
{
    std::ostringstream text;
    text << "0x" << std::hex << value;
    return text.str();
}

void LogFound(IDXGISwapChain* real, IDXGISwapChain* outer, bool proxied)
{
    if (g_loggedFound)
    {
        return;
    }
    g_loggedFound = true;
    DXGI_SWAP_CHAIN_DESC desc{};
    real->GetDesc(&desc);
    std::ostringstream line;
    line << "real swapchain " << Hex(reinterpret_cast<uintptr_t>(real)) << " (outer "
         << Hex(reinterpret_cast<uintptr_t>(outer)) << ", proxied " << (proxied ? "yes" : "no") << ") "
         << desc.BufferDesc.Width << "x" << desc.BufferDesc.Height << " format " << desc.BufferDesc.Format
         << " effect " << desc.SwapEffect << " buffers " << desc.BufferCount << " flags " << desc.Flags
         << " windowed " << desc.Windowed << " hwnd " << Hex(reinterpret_cast<uintptr_t>(desc.OutputWindow));
    Log(line.str());
}

std::string ModuleNameForAddress(const void* address)
{
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(address), &module)
        || !module)
    {
        return "unknown";
    }
    wchar_t name[MAX_PATH]{};
    if (GetModuleFileNameW(module, name, MAX_PATH) == 0)
    {
        return "unknown";
    }
    std::string text;
    for (const wchar_t* c = name; *c; ++c)
    {
        text += static_cast<char>(*c < 128 ? *c : '?');
    }
    return text;
}

HRESULT STDMETHODCALLTYPE HookPresent(IDXGISwapChain* self, UINT sync, UINT flags)
{
    using Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
    const auto original = reinterpret_cast<Fn>(g_originalPresent);
    if (self != g_real)
    {
        return original(self, sync, flags);
    }
    ++g_presentCalls;
    if (g_presentCalls % kLogEveryPresents == 0)
    {
        Log("real present: " + std::to_string(g_presentCalls) + " calls, sync " + std::to_string(sync)
            + " flags " + std::to_string(flags));
    }
    const auto handler = g_handler.load();
    if (handler && handler(self, sync, flags))
    {
        return S_OK;
    }
    return original(self, sync, flags);
}
}

namespace RealSwapchain
{
IDXGISwapChain* Find(IDXGISwapChain* outer)
{
    if (!outer)
    {
        return nullptr;
    }
    const ModuleRange range = RealModuleRange();
    void** outerVtable = *reinterpret_cast<void***>(outer);
    if (InRange(reinterpret_cast<uintptr_t>(outerVtable), range))
    {
        LogFound(outer, outer, false);
        return outer;
    }
    DXGI_SWAP_CHAIN_DESC outerDesc{};
    if (SUCCEEDED(outer->GetDesc(&outerDesc)))
    {
        std::array<uintptr_t, kInnerFieldCount> fields{};
        const uintptr_t* raw = reinterpret_cast<const uintptr_t*>(outer);
        for (size_t i = 0; i < fields.size(); ++i)
        {
            fields[i] = raw[i];
        }
        const auto found = FindInnerPointer(fields,
            [&](uintptr_t candidate)
            {
                if (!IsReadable(reinterpret_cast<const void*>(candidate), sizeof(void*)))
                {
                    return false;
                }
                void** vtable = *reinterpret_cast<void***>(candidate);
                if (!InRange(reinterpret_cast<uintptr_t>(vtable), range) || !IsReadable(vtable, sizeof(void*) * kVtableProbeSlots))
                {
                    return false;
                }
                DXGI_SWAP_CHAIN_DESC desc{};
                if (FAILED(reinterpret_cast<IDXGISwapChain*>(candidate)->GetDesc(&desc)))
                {
                    return false;
                }
                return desc.OutputWindow == outerDesc.OutputWindow
                    && desc.BufferDesc.Width == outerDesc.BufferDesc.Width
                    && desc.BufferDesc.Height == outerDesc.BufferDesc.Height;
            });
        if (found)
        {
            IDXGISwapChain* real = reinterpret_cast<IDXGISwapChain*>(fields[*found]);
            LogFound(real, outer, true);
            return real;
        }
    }
    if (!g_loggedNotFound)
    {
        g_loggedNotFound = true;
        Log("real swapchain not found (outer vtable " + Hex(reinterpret_cast<uintptr_t>(outerVtable))
            + " in module " + ModuleNameForAddress(outerVtable) + ")");
    }
    return nullptr;
}

bool InstallPresentHook(IDXGISwapChain* real)
{
    if (g_hooked)
    {
        return true;
    }
    if (!real)
    {
        return false;
    }
    void** vtable = *reinterpret_cast<void***>(real);
    g_originalPresent = vtable[kPresentSlot];
    g_real = real;
    if (!WriteVtableSlot(vtable, kPresentSlot, reinterpret_cast<void*>(&HookPresent)))
    {
        g_originalPresent = nullptr;
        g_real = nullptr;
        return false;
    }
    g_hooked = true;
    return true;
}

void SetPresentHandler(PresentHandler handler)
{
    g_handler.store(handler);
}
}
