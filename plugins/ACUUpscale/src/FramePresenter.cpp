#include "pch.h"

#include "FramePresenter.h"

#include "FenceWait.h"
#include "FrameGeneration.h"
#include "FsrBridge.h"
#include "PluginRuntime.h"
#include "RealSwapchain.h"
#include "UpscalePass.h"

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <chrono>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>

#pragma comment(lib, "d3d12.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kBuffers = 3;
constexpr uint64_t kLogEveryFrames = 600;
constexpr wchar_t kWindowClass[] = L"ACUUpscalePresenter";

std::atomic<bool> g_armed{false};
std::atomic<bool> g_failed{false};
std::atomic<bool> g_framegen{false};
std::atomic<int> g_inPresent{0};
std::mutex g_statusMutex;
std::string g_failReason;
UINT g_statusWidth = 0;
UINT g_statusHeight = 0;

std::atomic<HWND> g_child{nullptr};
HANDLE g_readyEvent = nullptr;
bool g_threadStarted = false;

ComPtr<ID3D11Device5> g_device11;
ComPtr<ID3D11DeviceContext4> g_context11;
ComPtr<ID3D12Device> g_device12;
ComPtr<ID3D12CommandQueue> g_queue;
std::array<ComPtr<ID3D12CommandAllocator>, kBuffers> g_allocators;
std::array<UINT64, kBuffers> g_allocatorFence{};
ComPtr<ID3D12GraphicsCommandList> g_list;
ComPtr<ID3D12Fence> g_fence12;
ComPtr<ID3D11Fence> g_fence11;
HANDLE g_fenceEvent = nullptr;
UINT64 g_fenceValue = 0;
UINT g_frameIndex = 0;

ComPtr<IDXGIFactory2> g_factory;
ComPtr<IDXGISwapChain3> g_swapchain12;
UINT g_swapWidth = 0;
UINT g_swapHeight = 0;
DXGI_FORMAT g_swapFormat = DXGI_FORMAT_UNKNOWN;

ComPtr<ID3D11Texture2D> g_shared11;
ComPtr<ID3D12Resource> g_shared12;
UINT g_texWidth = 0;
UINT g_texHeight = 0;
DXGI_FORMAT g_texFormat = DXGI_FORMAT_UNKNOWN;

uint64_t g_presented = 0;
double g_windowMs = 0.0;
uint64_t g_windowPrepared = 0;
std::chrono::steady_clock::time_point g_windowStart = std::chrono::steady_clock::now();
UINT g_lastPresentCount = 0;
uint64_t g_frameId = 0;
uint64_t g_lastEvaluated = 0;
ComPtr<ID3D12Resource> g_fgDepth;
ComPtr<ID3D12Resource> g_fgMotion;
ComPtr<ID3D12Resource> g_fgOutput;

struct PresentScope
{
    PresentScope()
    {
        ++g_inPresent;
    }
    ~PresentScope()
    {
        --g_inPresent;
    }
};

void DrainPresent()
{
    for (int waited = 0; g_inPresent.load() > 0 && waited < 2000; ++waited)
    {
        Sleep(1);
    }
}

DXGI_FORMAT RemoveSrgb(DXGI_FORMAT format)
{
    switch (format)
    {
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
        return DXGI_FORMAT_R8G8B8A8_UNORM;
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
        return DXGI_FORMAT_B8G8R8A8_UNORM;
    default:
        return format;
    }
}

HMODULE SystemDxgi()
{
    wchar_t systemDir[MAX_PATH]{};
    if (GetSystemDirectoryW(systemDir, MAX_PATH) == 0)
    {
        return nullptr;
    }
    return GetModuleHandleW((std::wstring(systemDir) + L"\\dxgi.dll").c_str());
}

bool IsSystemSwapchain(IDXGISwapChain* swapchain)
{
    void** vtable = *reinterpret_cast<void***>(swapchain);
    HMODULE fromAddress = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(vtable), &fromAddress))
    {
        return false;
    }
    return fromAddress == SystemDxgi();
}

void SetStatusSize(UINT width, UINT height)
{
    std::lock_guard lock(g_statusMutex);
    g_statusWidth = width;
    g_statusHeight = height;
}

void FailPresenter(const std::string& reason)
{
    {
        std::lock_guard lock(g_statusMutex);
        g_failReason = reason;
    }
    g_failed.store(true);
    g_armed.store(false);
    RealSwapchain::SetPresentHandler(nullptr);
    if (const HWND child = g_child.load())
    {
        PostMessageW(child, WM_APP, 0, 0);
    }
    Log("presenter off (" + reason + ")");
}

LRESULT CALLBACK ChildWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
    switch (message)
    {
    case WM_NCHITTEST:
        return HTTRANSPARENT;
    case WM_ERASEBKGND:
        return 1;
    case WM_APP:
        ShowWindow(hwnd, wParam ? SW_SHOW : SW_HIDE);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wParam, lParam);
    }
}

void ChildThread(HWND parent, int width, int height)
{
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW klass{};
    klass.cbSize = sizeof(klass);
    klass.lpfnWndProc = &ChildWndProc;
    klass.hInstance = instance;
    klass.lpszClassName = kWindowClass;
    RegisterClassExW(&klass);
    // Disabled: HTTRANSPARENT only works between same-thread windows and this one lives on its own thread.
    const HWND hwnd = CreateWindowExW(WS_EX_NOPARENTNOTIFY, kWindowClass, L"",
        WS_CHILD | WS_VISIBLE | WS_DISABLED | WS_CLIPSIBLINGS, 0, 0, width, height, parent, nullptr, instance, nullptr);
    if (hwnd)
    {
        g_child.store(hwnd);
    }
    SetEvent(g_readyEvent);
    if (!hwnd)
    {
        return;
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

bool EnsureChildWindow(HWND parent)
{
    if (const HWND child = g_child.load())
    {
        PostMessageW(child, WM_APP, 1, 0);
        return true;
    }
    if (!g_threadStarted)
    {
        RECT area{};
        GetClientRect(parent, &area);
        int width = area.right - area.left;
        int height = area.bottom - area.top;
        if (width <= 0 || height <= 0)
        {
            width = 8;
            height = 8;
        }
        g_readyEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!g_readyEvent)
        {
            return false;
        }
        std::thread([parent, width, height] { ChildThread(parent, width, height); }).detach();
        g_threadStarted = true;
    }
    WaitForSingleObject(g_readyEvent, 5000);
    return g_child.load() != nullptr;
}

bool WaitForGpu(UINT64 value)
{
    const FenceWait::Result result = FenceWait::Await(
        value,
        [&] { return g_fence12->GetCompletedValue(); },
        [&](uint64_t target) { return g_fence12->SetEventOnCompletion(target, g_fenceEvent); },
        [&] { return WaitForSingleObject(g_fenceEvent, 2000); });
    if (result)
    {
        return true;
    }
    FailPresenter(std::string("fence failure: ") + FenceWait::StatusName(result.status));
    return false;
}

bool EnsureD3D12(const FsrBridge::Shared& shared, std::string& reason)
{
    if (g_device12)
    {
        return true;
    }
    ComPtr<ID3D11DeviceContext> immediate;
    immediate.Attach(GetImmediateContext());
    if (!immediate)
    {
        reason = "no immediate context";
        return false;
    }
    ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    if (FAILED(device.As(&g_device11)) || FAILED(immediate.As(&g_context11)))
    {
        reason = "ID3D11Device5 or ID3D11DeviceContext4 unavailable";
        return false;
    }
    g_device12 = shared.device;
    g_queue = shared.queue;
    for (auto& allocator : g_allocators)
    {
        if (FAILED(g_device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
        {
            reason = "CreateCommandAllocator failed";
            return false;
        }
    }
    if (FAILED(g_device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_allocators[0].Get(), nullptr, IID_PPV_ARGS(&g_list))))
    {
        reason = "CreateCommandList failed";
        return false;
    }
    g_list->Close();
    if (FAILED(g_device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&g_fence12))))
    {
        reason = "CreateFence failed";
        return false;
    }
    HANDLE handle = nullptr;
    if (FAILED(g_device12->CreateSharedHandle(g_fence12.Get(), nullptr, GENERIC_ALL, nullptr, &handle)))
    {
        reason = "fence CreateSharedHandle failed";
        return false;
    }
    const HRESULT opened = g_device11->OpenSharedFence(handle, IID_PPV_ARGS(&g_fence11));
    CloseHandle(handle);
    if (FAILED(opened))
    {
        reason = "OpenSharedFence failed";
        return false;
    }
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_fenceEvent)
    {
        reason = "fence event failed";
        return false;
    }
    return true;
}

bool EnsureSwapchain(const FsrBridge::Shared& shared, UINT width, UINT height, DXGI_FORMAT format, bool framegen,
    std::string& reason)
{
    if (g_swapchain12)
    {
        return true;
    }
    HMODULE dxgi = SystemDxgi();
    if (!dxgi)
    {
        reason = "System32 dxgi.dll not found";
        return false;
    }
    using CreateFactory2 = HRESULT(WINAPI*)(UINT, REFIID, void**);
    const auto createFactory2 = reinterpret_cast<CreateFactory2>(GetProcAddress(dxgi, "CreateDXGIFactory2"));
    if (!createFactory2)
    {
        reason = "CreateDXGIFactory2 missing";
        return false;
    }
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(createFactory2(0, IID_PPV_ARGS(&factory))))
    {
        reason = "CreateDXGIFactory2 failed";
        return false;
    }
    const HWND child = g_child.load();
    if (!child)
    {
        reason = "no child window";
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = kBuffers;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    if (framegen)
    {
        IDXGISwapChain4* created = FrameGeneration::CreateSwapchain(shared, factory.Get(), child, desc, g_fence12.Get());
        if (!created)
        {
            reason = "frame generation swapchain failed: " + FrameGeneration::Status();
            return false;
        }
        if (FAILED(created->QueryInterface(IID_PPV_ARGS(&g_swapchain12))))
        {
            FrameGeneration::Destroy();
            reason = "swapchain QI failed";
            return false;
        }
    }
    else
    {
        ComPtr<IDXGISwapChain1> swapchain1;
        if (FAILED(factory->CreateSwapChainForHwnd(g_queue.Get(), child, &desc, nullptr, nullptr, &swapchain1)))
        {
            reason = "CreateSwapChainForHwnd failed";
            return false;
        }
        if (FAILED(swapchain1.As(&g_swapchain12)))
        {
            reason = "swapchain QI failed";
            return false;
        }
    }
    g_factory = factory;
    g_swapWidth = width;
    g_swapHeight = height;
    g_swapFormat = format;
    Log(std::string("presenter swapchain ") + (IsSystemSwapchain(g_swapchain12.Get()) ? "real" : "wrapped"));
    return true;
}

bool CreateSharedTexture(UINT width, UINT height, DXGI_FORMAT format)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    ComPtr<ID3D11Texture2D> shared11;
    if (FAILED(g_device11->CreateTexture2D(&desc, nullptr, &shared11)))
    {
        return false;
    }
    ComPtr<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    if (FAILED(shared11.As(&resource))
        || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
    {
        return false;
    }
    ComPtr<ID3D12Resource> shared12;
    const HRESULT opened = g_device12->OpenSharedHandle(handle, IID_PPV_ARGS(&shared12));
    CloseHandle(handle);
    if (FAILED(opened))
    {
        return false;
    }
    g_shared11 = shared11;
    g_shared12 = shared12;
    g_texWidth = width;
    g_texHeight = height;
    g_texFormat = format;
    return true;
}

bool SyncSize(ID3D11Texture2D* backBuffer)
{
    D3D11_TEXTURE2D_DESC backDesc{};
    backBuffer->GetDesc(&backDesc);
    const DXGI_FORMAT format = RemoveSrgb(backDesc.Format);
    const UINT width = backDesc.Width;
    const UINT height = backDesc.Height;
    if (g_shared11 && width == g_texWidth && height == g_texHeight && format == g_texFormat)
    {
        return true;
    }
    if (!WaitForGpu(g_fenceValue))
    {
        return false;
    }
    if (width != g_swapWidth || height != g_swapHeight || format != g_swapFormat)
    {
        if (FAILED(g_swapchain12->ResizeBuffers(kBuffers, width, height, format, 0)))
        {
            FailPresenter("ResizeBuffers failed");
            return false;
        }
        g_swapWidth = width;
        g_swapHeight = height;
        g_swapFormat = format;
        if (const HWND child = g_child.load())
        {
            SetWindowPos(child, nullptr, 0, 0, static_cast<int>(width), static_cast<int>(height),
                SWP_ASYNCWINDOWPOS | SWP_NOACTIVATE | SWP_NOZORDER);
        }
        SetStatusSize(width, height);
    }
    if (!CreateSharedTexture(width, height, format))
    {
        FailPresenter("shared texture failed");
        return false;
    }
    return true;
}

void CopyToShared(ID3D11Texture2D* backBuffer)
{
    g_context11->CopyResource(g_shared11.Get(), backBuffer);
    g_context11->Signal(g_fence11.Get(), ++g_fenceValue);
    g_context11->Flush();
    g_queue->Wait(g_fence12.Get(), g_fenceValue);
}

// True when FSR evaluated a new frame since the last present. Runs before CopyToShared raises the fence,
// so the drain below only covers earlier frames.
bool ConsumeEvaluatedFrame(const FsrBridge::Shared& shared)
{
    if (shared.evaluatedFrames == g_lastEvaluated)
    {
        return false;
    }
    g_lastEvaluated = shared.evaluatedFrames;
    if (shared.depth != g_fgDepth.Get() || shared.motion != g_fgMotion.Get() || shared.output != g_fgOutput.Get())
    {
        if (!WaitForGpu(g_fenceValue))
        {
            return false;
        }
        g_fgDepth = shared.depth;
        g_fgMotion = shared.motion;
        g_fgOutput = shared.output;
    }
    return true;
}

ComPtr<ID3D12Resource> BeginFrame(UINT slot)
{
    if (!WaitForGpu(g_allocatorFence[slot]))
    {
        return nullptr;
    }
    g_allocators[slot]->Reset();
    g_list->Reset(g_allocators[slot].Get(), nullptr);
    ComPtr<ID3D12Resource> back12;
    if (FAILED(g_swapchain12->GetBuffer(g_swapchain12->GetCurrentBackBufferIndex(), IID_PPV_ARGS(&back12))))
    {
        FailPresenter("swapchain GetBuffer failed");
        return nullptr;
    }
    return back12;
}

void CopyToBackBuffer(ID3D12Resource* back12)
{
    D3D12_RESOURCE_BARRIER enter{};
    enter.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    enter.Transition.pResource = back12;
    enter.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    enter.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    enter.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_DEST;
    g_list->ResourceBarrier(1, &enter);
    g_list->CopyResource(back12, g_shared12.Get());
    D3D12_RESOURCE_BARRIER leave = enter;
    leave.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    leave.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    g_list->ResourceBarrier(1, &leave);
}

// PresentCount counts what reached the screen, so with frame generation it includes generated frames.
std::string DisplayedRate(double seconds)
{
    DXGI_FRAME_STATISTICS stats{};
    if (seconds <= 0.0 || FAILED(g_swapchain12->GetFrameStatistics(&stats)))
    {
        return ", displayed fps n/a";
    }
    const UINT previous = std::exchange(g_lastPresentCount, stats.PresentCount);
    if (previous == 0)
    {
        return ", displayed fps (baseline)";
    }
    const UINT presents = stats.PresentCount - previous;
    std::ostringstream text;
    text.precision(1);
    text << std::fixed << ", game fps " << kLogEveryFrames / seconds << ", displayed fps " << presents / seconds;
    return text.str();
}

bool PresentAndMeasure(const std::chrono::steady_clock::time_point& started, bool prepared, UINT sync)
{
    if (FAILED(g_swapchain12->Present(sync ? 1 : 0, 0)))
    {
        FailPresenter("Present failed");
        return false;
    }
    ++g_presented;
    g_windowMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    if (prepared)
    {
        ++g_windowPrepared;
    }
    if (g_presented % kLogEveryFrames == 0)
    {
        std::ostringstream line;
        line.precision(3);
        line << "presenter: " << g_presented << " frames, avg copy+present ms " << std::fixed
             << g_windowMs / static_cast<double>(kLogEveryFrames);
        if (g_framegen.load())
        {
            line << ", fg prepared " << g_windowPrepared << "/" << kLogEveryFrames;
        }
        const auto now = std::chrono::steady_clock::now();
        line << DisplayedRate(std::chrono::duration<double>(now - g_windowStart).count());
        g_windowStart = now;
        Log(line.str());
        g_windowMs = 0.0;
        g_windowPrepared = 0;
    }
    return true;
}

bool OnPresent(IDXGISwapChain* real, UINT sync, UINT /*flags*/)
{
    const PresentScope inPresent;
    ComPtr<ID3D11Texture2D> backBuffer;
    if (FAILED(real->GetBuffer(0, IID_PPV_ARGS(&backBuffer))))
    {
        FailPresenter("GetBuffer failed");
        return false;
    }
    if (!SyncSize(backBuffer.Get()))
    {
        return false;
    }
    const auto started = std::chrono::steady_clock::now();
    const std::optional<FsrBridge::Shared> shared = FsrBridge::SharedState();
    const bool wantFg = g_framegen.load() && shared.has_value();
    const bool wantPrepare = wantFg && ConsumeEvaluatedFrame(*shared);
    const uint64_t frameId = ++g_frameId;
    CopyToShared(backBuffer.Get());
    const UINT slot = g_frameIndex % kBuffers;
    const ComPtr<ID3D12Resource> back12 = BeginFrame(slot);
    if (!back12)
    {
        return false;
    }
    CopyToBackBuffer(back12.Get());
    const bool prepared = wantPrepare && FrameGeneration::Prepare(g_list.Get(), *shared, frameId);
    g_list->Close();
    ID3D12CommandList* lists[] = {g_list.Get()};
    g_queue->ExecuteCommandLists(1, lists);
    g_queue->Signal(g_fence12.Get(), ++g_fenceValue);
    if (g_framegen.load())
    {
        FrameGeneration::Submitted(g_fenceValue);
    }
    g_allocatorFence[slot] = g_fenceValue;
    ++g_frameIndex;
    g_context11->Wait(g_fence11.Get(), g_fenceValue);
    if (wantFg)
    {
        FrameGeneration::Configure(frameId, prepared, UpscalePass::HudlessRequested());
    }
    return PresentAndMeasure(started, prepared, sync);
}

void TeardownSwapchain()
{
    const bool drained = WaitForGpu(g_fenceValue);
    if (g_framegen.load() && drained)
    {
        FrameGeneration::Destroy();
    }
    g_swapchain12.Reset();
    g_swapWidth = 0;
    g_swapHeight = 0;
    g_swapFormat = DXGI_FORMAT_UNKNOWN;
    g_fgDepth.Reset();
    g_fgMotion.Reset();
    g_fgOutput.Reset();
    g_lastPresentCount = 0;
    g_framegen.store(false);
}

bool Arm()
{
    const bool framegen = UpscalePass::FrameGenerationRequested();
    const std::optional<FsrBridge::Shared> shared = FsrBridge::SharedState();
    if (!shared)
    {
        return false;
    }
    IDXGISwapChain* outer = GameSwapchain();
    if (!outer)
    {
        FailPresenter("no game swapchain");
        return false;
    }
    IDXGISwapChain* real = RealSwapchain::Find(outer);
    if (!real)
    {
        FailPresenter("real swapchain not found");
        return false;
    }
    if (!RealSwapchain::InstallPresentHook(real))
    {
        FailPresenter("Present hook failed");
        return false;
    }
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(real->GetDesc(&desc)))
    {
        FailPresenter("GetDesc failed");
        return false;
    }
    if (!EnsureChildWindow(desc.OutputWindow))
    {
        FailPresenter("child window failed");
        return false;
    }
    std::string reason;
    if (!EnsureD3D12(*shared, reason))
    {
        FailPresenter(reason);
        return false;
    }
    const DXGI_FORMAT format = RemoveSrgb(desc.BufferDesc.Format);
    if (!EnsureSwapchain(*shared, desc.BufferDesc.Width, desc.BufferDesc.Height, format, framegen, reason))
    {
        FailPresenter(reason);
        return false;
    }
    if (const HWND child = g_child.load())
    {
        PostMessageW(child, WM_APP, 1, 0);
    }
    RealSwapchain::SetPresentHandler(&OnPresent);
    g_armed.store(true);
    g_framegen.store(framegen);
    SetStatusSize(desc.BufferDesc.Width, desc.BufferDesc.Height);
    // The game's own format matters: a flip-model swapchain cannot be _SRGB, so presenting its bits as UNORM
    // would hand DWM a different transfer function than the game's swapchain had.
    Log("presenter on " + std::to_string(desc.BufferDesc.Width) + "x" + std::to_string(desc.BufferDesc.Height)
        + " format " + std::to_string(format) + " (game back buffer format " + std::to_string(desc.BufferDesc.Format) + ")"
        + (framegen ? " (frame generation)" : ""));
    return true;
}
}

namespace FramePresenter
{
void Tick()
{
    if (!UpscalePass::Present12Requested())
    {
        if (g_armed.exchange(false))
        {
            RealSwapchain::SetPresentHandler(nullptr);
            if (const HWND child = g_child.load())
            {
                PostMessageW(child, WM_APP, 0, 0);
            }
            Log("presenter off (token off)");
        }
        if (g_swapchain12)
        {
            DrainPresent();
            TeardownSwapchain();
        }
        g_failed.store(false);
        std::lock_guard lock(g_statusMutex);
        g_failReason.clear();
        return;
    }
    if (g_armed.load() && g_framegen.load() != UpscalePass::FrameGenerationRequested())
    {
        RealSwapchain::SetPresentHandler(nullptr);
        DrainPresent();
        TeardownSwapchain();
        g_armed.store(false);
        Log("presenter off (mode changed)");
    }
    if (g_armed.load() || g_failed.load())
    {
        return;
    }
    Arm();
}

std::string Status()
{
    std::lock_guard lock(g_statusMutex);
    if (g_failed.load())
    {
        return "presenter failed: " + g_failReason;
    }
    if (g_armed.load())
    {
        std::string status = "presenter on " + std::to_string(g_statusWidth) + "x" + std::to_string(g_statusHeight);
        if (g_framegen.load())
        {
            status += " (frame generation, provider " + FrameGeneration::Status() + ")";
        }
        return status;
    }
    return "presenter off";
}
}
