#include "pch.h"

#include "FsrBridge.h"
#include "FenceWait.h"
#include "PluginRuntime.h"
#include "UpscaleMath.h"
#include "Common_Plugins/Common_PluginSide.h"
#include "../nr_bridge/acu_nr_bridge.h"
#include "NrGpu.h"
#include "NrWatchdog.h"

#include <d3d11_4.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <winternl.h>
#include <d3dkmthk.h>
#include <wrl/client.h>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

#include <ffx_api.h>
// ffx_api_loader.h only compiles its GetProcAddress body when MSBuild's _WINDOWS is defined.
#ifndef _WINDOWS
#define _WINDOWS
#endif
#include <ffx_api_loader.h>
#include <ffx_api_types.h>
#include <dx12/ffx_api_dx12.h>
#include <ffx_upscale.h>

#pragma comment(lib, "d3d12.lib")

using Microsoft::WRL::ComPtr;

namespace
{
constexpr UINT kFramesInFlight = 2;
constexpr float kMetersPerUnit = 1.0f;

struct SharedTexture
{
    ComPtr<ID3D11Texture2D> d3d11;
    ComPtr<ID3D12Resource> d3d12;
};

struct Provider
{
    uint64_t id;
    std::string name;
};

struct Bridge
{
    ComPtr<ID3D11Device5> device11;
    ComPtr<ID3D11DeviceContext4> context11;
    ComPtr<ID3D11Fence> fence11;
    ComPtr<ID3D12Device> device12;
    ComPtr<ID3D12CommandQueue> queue;
    std::array<ComPtr<ID3D12CommandAllocator>, kFramesInFlight> allocators;
    std::array<UINT64, kFramesInFlight> allocatorFence{};
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence12;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    UINT frameIndex = 0;
    SharedTexture color, depth, motion, fgMotion, output;
    unsigned renderWidth = 0, renderHeight = 0, outputWidth = 0, outputHeight = 0;
    HMODULE loader = nullptr;
    ffxFunctions fn{};
    ffxContext context = nullptr;
    std::vector<std::pair<uint64_t, ffxContext>> retiredContexts;
    bool contextDepthInverted = false;
    bool contextDebug = false;
    int contextProviderMajor = 0;
    std::vector<Provider> providers;
    std::string provider;
    FsrBridge::Frame lastFrame;
    uint64_t evaluatedFrames = 0;
    std::mutex frameMutex;
    bool initialized = false;
    bool failed = false;
    std::string status = "not started";
    HMODULE nrModule = nullptr;
    AcuNrCreateFn nrCreate = nullptr;
    AcuNrStateFn nrState = nullptr;
    AcuNrStatusFn nrStatus = nullptr;
    AcuNrRunFn nrRun = nullptr;
    AcuNrDestroyFn nrDestroy = nullptr;
    bool nrLoadTried = false;
    AcuNr* nr = nullptr;
    unsigned nrWidth = 0, nrHeight = 0;
    int nrReuse = 0;
    int nrQueuePriority = 0;
    std::string nrGpu;
    bool nrSmall = false;
    std::wstring nrRoot;
    std::wstring nrLogPath;
    std::string nrProblem;
    NrWatchdog::Watchdog nrWatchdog;
    double nrNextCheck = 0.0;
    std::string nrPauseNote;
};

Bridge g;

bool Fail(const std::string& why)
{
    g.failed = true;
    g.status = "failed: " + why;
    Log("FSR bridge " + g.status);
    return false;
}

void FfxMessage(uint32_t type, const wchar_t* message)
{
    std::string text;
    for (const wchar_t* c = message; c && *c; ++c)
    {
        text += static_cast<char>(*c < 128 ? *c : '?');
    }
    Log("FSR message " + std::to_string(type) + ": " + text);
}

bool CreateD3D12(ID3D11DeviceContext* immediate)
{
    ComPtr<ID3D11Device> device;
    immediate->GetDevice(&device);
    if (FAILED(device.As(&g.device11)) || FAILED(immediate->QueryInterface(IID_PPV_ARGS(&g.context11))))
    {
        return Fail("ID3D11Device5 or ID3D11DeviceContext4 unavailable");
    }
    ComPtr<IDXGIDevice> dxgiDevice;
    ComPtr<IDXGIAdapter> adapter;
    if (FAILED(device.As(&dxgiDevice)) || FAILED(dxgiDevice->GetAdapter(&adapter)))
    {
        return Fail("no DXGI adapter");
    }
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&g.device12))))
    {
        return Fail("D3D12CreateDevice");
    }
    D3D12_COMMAND_QUEUE_DESC queueDesc{D3D12_COMMAND_LIST_TYPE_DIRECT};
    if (FAILED(g.device12->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(&g.queue))))
    {
        return Fail("CreateCommandQueue");
    }
    for (auto& allocator : g.allocators)
    {
        if (FAILED(g.device12->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocator))))
        {
            return Fail("CreateCommandAllocator");
        }
    }
    if (FAILED(g.device12->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g.allocators[0].Get(), nullptr, IID_PPV_ARGS(&g.list))))
    {
        return Fail("CreateCommandList");
    }
    g.list->Close();
    return true;
}

bool CreateSharedFence()
{
    if (FAILED(g.device12->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&g.fence12))))
    {
        return Fail("CreateFence");
    }
    HANDLE handle = nullptr;
    if (FAILED(g.device12->CreateSharedHandle(g.fence12.Get(), nullptr, GENERIC_ALL, nullptr, &handle)))
    {
        return Fail("fence CreateSharedHandle");
    }
    const HRESULT opened = g.device11->OpenSharedFence(handle, IID_PPV_ARGS(&g.fence11));
    CloseHandle(handle);
    if (FAILED(opened))
    {
        return Fail("OpenSharedFence");
    }
    g.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    return true;
}

// The ACUFixes loader offers every DLL in plugins\ as a plugin to load, so FidelityFX lives in a subfolder.
constexpr char kFidelityFxFolder[] = "ACUUpscale-fidelityfx";

std::wstring FidelityFxPath(const char* name)
{
    return (AbsolutePathInThisDLLDirectory(kFidelityFxFolder) / name).wstring();
}

// The loader looks providers up by bare name; a module already loaded under that name wins the search,
// so loading them from our folder first avoids touching the process-wide DLL search path.
void PreloadProviderDlls()
{
    for (const char* name : {"amd_fidelityfx_upscaler_dx12.dll", "amd_fidelityfx_dx12.dll", "amd_fidelityfx_framegeneration_dx12.dll"})
    {
        const std::wstring path = FidelityFxPath(name);
        if (LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH))
        {
            Log(std::string("FSR preloaded ") + name);
        }
    }
}

bool LoadProviders()
{
    PreloadProviderDlls();
    const std::wstring path = FidelityFxPath("amd_fidelityfx_loader_dx12.dll");
    g.loader = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!g.loader)
    {
        return Fail("amd_fidelityfx_loader_dx12.dll not found in plugins/ACUUpscale-fidelityfx");
    }
    ffxLoadFunctions(&g.fn, g.loader);
    if (!g.fn.CreateContext || !g.fn.Dispatch || !g.fn.Query || !g.fn.DestroyContext)
    {
        return Fail("loader exports missing");
    }
    uint64_t count = 0;
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    query.device = g.device12.Get();
    query.outputCount = &count;
    if (g.fn.Query(nullptr, &query.header) != FFX_API_RETURN_OK || count == 0)
    {
        return Fail("no upscaler providers (is amd_fidelityfx_upscaler_dx12.dll next to the loader?)");
    }
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    query.versionIds = ids.data();
    query.versionNames = names.data();
    if (g.fn.Query(nullptr, &query.header) != FFX_API_RETURN_OK)
    {
        return Fail("provider query");
    }
    for (uint64_t i = 0; i < count; ++i)
    {
        g.providers.push_back({ids[i], names[i] ? names[i] : ""});
        Log("FSR provider: " + g.providers.back().name);
    }
    return true;
}

bool Initialize(ID3D11DeviceContext* immediate)
{
    if (g.initialized || g.failed)
    {
        return g.initialized;
    }
    g.initialized = CreateD3D12(immediate) && CreateSharedFence() && LoadProviders();
    return g.initialized;
}

bool WaitForGpu(UINT64 value)
{
    const FenceWait::Result result = FenceWait::Await(
        value,
        [&] { return g.fence12->GetCompletedValue(); },
        [&](uint64_t target) { return g.fence12->SetEventOnCompletion(target, g.fenceEvent); },
        [&] { return WaitForSingleObject(g.fenceEvent, 2000); });
    if (result)
    {
        return true;
    }
    return Fail(std::string("fence failure: ") + FenceWait::StatusName(result.status));
}

bool CreateSharedTexture(SharedTexture& texture, unsigned width, unsigned height, DXGI_FORMAT format, bool unordered)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (unordered ? D3D11_BIND_UNORDERED_ACCESS : 0);
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    texture = {};
    if (FAILED(g.device11->CreateTexture2D(&desc, nullptr, &texture.d3d11)))
    {
        return Fail("shared CreateTexture2D");
    }
    ComPtr<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    if (FAILED(texture.d3d11.As(&resource))
        || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
    {
        return Fail("texture CreateSharedHandle");
    }
    const HRESULT opened = g.device12->OpenSharedHandle(handle, IID_PPV_ARGS(&texture.d3d12));
    CloseHandle(handle);
    return SUCCEEDED(opened) || Fail("OpenSharedHandle");
}

bool TryCreateSharedTexture(SharedTexture& texture, unsigned width, unsigned height, DXGI_FORMAT format, bool unordered)
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (unordered ? D3D11_BIND_UNORDERED_ACCESS : 0);
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;
    texture = {};
    if (FAILED(g.device11->CreateTexture2D(&desc, nullptr, &texture.d3d11)))
    {
        texture = {};
        return false;
    }
    ComPtr<IDXGIResource1> resource;
    HANDLE handle = nullptr;
    if (FAILED(texture.d3d11.As(&resource))
        || FAILED(resource->CreateSharedHandle(nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &handle)))
    {
        texture = {};
        return false;
    }
    const HRESULT opened = g.device12->OpenSharedHandle(handle, IID_PPV_ARGS(&texture.d3d12));
    CloseHandle(handle);
    if (FAILED(opened))
    {
        texture = {};
        return false;
    }
    return true;
}

void DestroyNeural()
{
    if (g.nr)
    {
        g.nrDestroy(g.nr);
        g.nr = nullptr;
    }
}

void CollectRetiredContexts()
{
    if (!g.fence12 || g.retiredContexts.empty())
    {
        return;
    }
    const UINT64 completed = g.fence12->GetCompletedValue();
    if (completed == UINT64_MAX)
    {
        return;
    }
    for (auto it = g.retiredContexts.begin(); it != g.retiredContexts.end();)
    {
        if (it->first <= completed)
        {
            g.fn.DestroyContext(&it->second, nullptr);
            it = g.retiredContexts.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void RetireContext(ffxContext context)
{
    if (!context)
    {
        return;
    }
    if (!g.fence12 || g.fence12->GetCompletedValue() == UINT64_MAX)
    {
        return;
    }
    g.retiredContexts.emplace_back(g.fenceValue, context);
}

bool EnsureTextures(const FsrBridge::Frame& frame)
{
    if (g.renderWidth == frame.renderWidth && g.renderHeight == frame.renderHeight
        && g.outputWidth == frame.outputWidth && g.outputHeight == frame.outputHeight)
    {
        if (!g.fgMotion.d3d12.Get())
        {
            TryCreateSharedTexture(g.fgMotion, g.renderWidth, g.renderHeight, DXGI_FORMAT_R16G16_FLOAT, false);
        }
        return true;
    }
    if (!WaitForGpu(g.fenceValue))
    {
        return false;
    }
    // The bridge holds the old textures: it is rebuilt on the new ones.
    DestroyNeural();
    g.renderWidth = frame.renderWidth;
    g.renderHeight = frame.renderHeight;
    g.outputWidth = frame.outputWidth;
    g.outputHeight = frame.outputHeight;
    if (!CreateSharedTexture(g.color, g.renderWidth, g.renderHeight, DXGI_FORMAT_R8G8B8A8_UNORM, false)
        || !CreateSharedTexture(g.depth, g.renderWidth, g.renderHeight, DXGI_FORMAT_R32_FLOAT, false)
        || !CreateSharedTexture(g.motion, g.renderWidth, g.renderHeight, DXGI_FORMAT_R16G16_FLOAT, false)
        || !CreateSharedTexture(g.output, g.outputWidth, g.outputHeight, DXGI_FORMAT_R8G8B8A8_UNORM, true))
    {
        return false;
    }
    TryCreateSharedTexture(g.fgMotion, g.renderWidth, g.renderHeight, DXGI_FORMAT_R16G16_FLOAT, false);
    return true;
}

bool LoadNeural()
{
    if (g.nrLoadTried)
    {
        return g.nrModule && g.nrCreate;
    }
    g.nrLoadTried = true;
    // Subfolder: the ACUFixes loader lists every DLL in plugins\ as a loadable plugin.
    const std::wstring path = (AbsolutePathInThisDLLDirectory("ACUUpscale-nr") / "acu_nr_bridge.dll").wstring();
    g.nrModule = LoadLibraryExW(path.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (g.nrModule)
    {
        g.nrCreate = reinterpret_cast<AcuNrCreateFn>(GetProcAddress(g.nrModule, "acu_nr_create"));
        g.nrState = reinterpret_cast<AcuNrStateFn>(GetProcAddress(g.nrModule, "acu_nr_state"));
        g.nrStatus = reinterpret_cast<AcuNrStatusFn>(GetProcAddress(g.nrModule, "acu_nr_status"));
        g.nrRun = reinterpret_cast<AcuNrRunFn>(GetProcAddress(g.nrModule, "acu_nr_run"));
        g.nrDestroy = reinterpret_cast<AcuNrDestroyFn>(GetProcAddress(g.nrModule, "acu_nr_destroy"));
    }
    if (!g.nrModule || !g.nrCreate || !g.nrState || !g.nrStatus || !g.nrRun || !g.nrDestroy)
    {
        g.nrProblem = "no se encontró ACUUpscale-nr/acu_nr_bridge.dll";
        Log("FSR neural: " + g.nrProblem);
        return false;
    }
    return true;
}

template <typename Fn>
Fn Gdi32Function(const char* name)
{
    const HMODULE gdi32 = GetModuleHandleW(L"gdi32.dll");
    return gdi32 ? reinterpret_cast<Fn>(GetProcAddress(gdi32, name)) : nullptr;
}

int64_t PciLocationFromAddress(const D3DKMT_ADAPTERADDRESS& address)
{
    if (address.BusNumber > 0xFF || address.DeviceNumber > 31 || address.FunctionNumber > 7)
    {
        return -1;
    }
    return (int64_t(address.BusNumber) << 8) | (address.DeviceNumber << 3) | address.FunctionNumber;
}

// A display driver's second LUID for the game's card has no PCI address (bus 0xFFFFFFFF): -1.
int64_t QueryPciLocation(LUID luid)
{
    static const auto open = Gdi32Function<PFND3DKMT_OPENADAPTERFROMLUID>("D3DKMTOpenAdapterFromLuid");
    static const auto query = Gdi32Function<PFND3DKMT_QUERYADAPTERINFO>("D3DKMTQueryAdapterInfo");
    static const auto close = Gdi32Function<PFND3DKMT_CLOSEADAPTER>("D3DKMTCloseAdapter");
    if (!open || !query || !close)
    {
        return -1;
    }
    D3DKMT_OPENADAPTERFROMLUID opened{};
    opened.AdapterLuid = luid;
    if (open(&opened) != 0)
    {
        return -1;
    }
    D3DKMT_ADAPTERADDRESS address{};
    D3DKMT_QUERYADAPTERINFO info{};
    info.hAdapter = opened.hAdapter;
    info.Type = KMTQAITYPE_ADAPTERADDRESS;
    info.pPrivateDriverData = &address;
    info.PrivateDriverDataSize = sizeof(address);
    const bool ok = query(&info) == 0;
    D3DKMT_CLOSEADAPTER closing{};
    closing.hAdapter = opened.hAdapter;
    close(&closing);
    return ok ? PciLocationFromAddress(address) : -1;
}

// DXGI has no integrated flag; D3D12 reports a unified memory architecture for an integrated GPU.
bool IsIntegratedAdapter(IDXGIAdapter1* adapter)
{
    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device))))
    {
        return false;
    }
    D3D12_FEATURE_DATA_ARCHITECTURE architecture{};
    if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &architecture, sizeof(architecture))))
    {
        return false;
    }
    return architecture.UMA != FALSE;
}

double NowSeconds()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

void EnsureNeural(const FsrBridge::Frame& frame)
{
    if (!frame.neural)
    {
        g.nrWatchdog = {};
        g.nrNextCheck = 0.0;
        g.nrPauseNote.clear();
        DestroyNeural();
        g.nrProblem.clear();
        return;
    }
    if (!LoadNeural())
    {
        return;
    }
    if (g.nr && g.nrWidth == frame.renderWidth && g.nrHeight == frame.renderHeight && g.nrReuse == frame.neuralReuse
        && g.nrSmall == frame.neuralSmall && g.nrQueuePriority == frame.neuralQueuePriority
        && g.nrGpu == frame.neuralGpu)
    {
        return;
    }
    if (g.nr)
    {
        g.nrWatchdog = {};
        g.nrNextCheck = 0.0;
        g.nrPauseNote.clear();
    }
    DestroyNeural();
    wchar_t localAppData[MAX_PATH]{};
    GetEnvironmentVariableW(L"LOCALAPPDATA", localAppData, MAX_PATH);
    // g.nrRoot/nrLogPath outlive the call; the bridge builds on a worker thread after acu_nr_create returns.
    g.nrRoot = std::wstring(localAppData) + L"\\acu-modding\\nr\\inst";
    g.nrLogPath = AbsolutePathInThisDLLDirectory("acu_nr_bridge.log").wstring();
    AcuNrConfig config{};
    config.size = sizeof(config);
    config.root = g.nrRoot.c_str();
    config.logPath = g.nrLogPath.c_str();
    config.width = frame.renderWidth;
    config.height = frame.renderHeight;
    config.colour = g.color.d3d12.Get();
    config.depth = g.depth.d3d12.Get();
    config.motion = g.motion.d3d12.Get();
    config.reuseEvery = frame.neuralReuse;
    config.network = frame.neuralSmall ? 1 : 0;
    config.queuePriority = frame.neuralQueuePriority;
    {
        // ID3D12Device has no IDXGIDevice: QueryInterface for it fails and the LUID stayed zero.
        const LUID gameLuid = g.device12->GetAdapterLuid();
        std::vector<NrGpu::Adapter> dxgiAdapters;
        ComPtr<IDXGIFactory1> factory;
        if (SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        {
            ComPtr<IDXGIAdapter1> enumerated;
            for (UINT index = 0; factory->EnumAdapters1(index, &enumerated) == S_OK; enumerated.Reset(), ++index)
            {
                DXGI_ADAPTER_DESC1 desc{};
                if (FAILED(enumerated->GetDesc1(&desc)))
                {
                    continue;
                }
                NrGpu::Adapter adapter;
                for (const wchar_t* c = desc.Description; *c; ++c)
                {
                    adapter.name += static_cast<char>(*c < 128 ? *c : '?');
                }
                adapter.vendor = desc.VendorId;
                adapter.dedicatedBytes = desc.DedicatedVideoMemory;
                adapter.luidLow = desc.AdapterLuid.LowPart;
                adapter.luidHigh = desc.AdapterLuid.HighPart;
                adapter.software = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;
                adapter.deviceId = desc.DeviceId;
                adapter.subsysId = desc.SubSysId;
                adapter.revision = desc.Revision;
                if (adapter.vendor == 0x1002 && !adapter.software)
                {
                    adapter.integrated = IsIntegratedAdapter(enumerated.Get());
                    adapter.pciLocation = QueryPciLocation(desc.AdapterLuid);
                }
                dxgiAdapters.push_back(adapter);
            }
        }
        const NrGpu::Luid net = NrGpu::PickNetworkGpu(
            dxgiAdapters, NrGpu::Luid{gameLuid.LowPart, gameLuid.HighPart}, frame.neuralGpu);
        config.networkLuidLow = net.low;
        config.networkLuidHigh = net.high;
        if (!frame.neuralGpu.empty() && frame.neuralGpu != "game" && net.low == gameLuid.LowPart
            && net.high == gameLuid.HighPart)
        {
            Log("FSR neural: nr_gpu=" + frame.neuralGpu + " sin coincidencia: uso la GPU del juego");
        }
    }
    g.nr = g.nrCreate(g.queue.Get(), &config);
    g.nrNextCheck = NowSeconds() + NrWatchdog::kCreateGraceSeconds;
    g.nrWidth = frame.renderWidth;
    g.nrHeight = frame.renderHeight;
    g.nrReuse = frame.neuralReuse;
    g.nrSmall = frame.neuralSmall;
    g.nrQueuePriority = frame.neuralQueuePriority;
    g.nrGpu = frame.neuralGpu;
    if (!g.nr)
    {
        g.nrProblem = "no se pudo crear la red neuronal";
        Log("FSR neural: " + g.nrProblem);
    }
    else
    {
        g.nrProblem.clear();
    }
}

bool NrWatchdogAllowsRun()
{
    const double now = NowSeconds();
    if (NrWatchdog::IsPaused(g.nrWatchdog, now))
    {
        g.nrPauseNote = "pausado por lentitud (" + std::to_string(int(std::lround(g.nrWatchdog.lastSlowMs)))
            + " ms por trabajo); reintento en " + std::to_string(int(std::ceil(g.nrWatchdog.pausedUntil - now))) + " s";
        return false;
    }
    g.nrPauseNote.clear();
    if (!g.nr || g.nrState(g.nr) != ACU_NR_READY || now < g.nrNextCheck)
    {
        return true;
    }
    g.nrNextCheck = now + 1.0;
    const NrWatchdog::WatchStep step = NrWatchdog::StepWatchdog(
        g.nrWatchdog, now, NrWatchdog::GpuMsFromStatus(g.nrStatus(g.nr)));
    g.nrWatchdog = step.next;
    if (step.action == NrWatchdog::WatchAction::kRebuild)
    {
        Log("FSR neural: red lenta (" + std::to_string(int(std::lround(g.nrWatchdog.lastSlowMs))) + " ms); se reconstruye");
        DestroyNeural();
        return false;
    }
    if (step.action == NrWatchdog::WatchAction::kPause)
    {
        Log("FSR neural: red lenta (" + std::to_string(int(std::lround(g.nrWatchdog.lastSlowMs))) + " ms); pausa "
            + std::to_string(int(NrWatchdog::kPauseSeconds)) + " s");
        return false;
    }
    return true;
}

uint64_t ChooseProvider(int major)
{
    std::vector<std::string> names;
    for (const Provider& provider : g.providers)
    {
        names.push_back(provider.name);
    }
    std::optional<size_t> index = FindProviderIndex(names, major);
    if (!index)
    {
        index = FindProviderIndex(names, 4);
    }
    if (index)
    {
        g.provider = g.providers[*index].name;
        return g.providers[*index].id;
    }
    g.provider = g.providers.front().name;
    return 0;
}

// FSR 4.x fails every dispatch (error 6) of a context created with the debug flags, and the bridge stays failed.
bool UsesDebug(const FsrBridge::Frame& frame)
{
    return frame.debug && frame.providerMajor < 4;
}

uint32_t CreateFlags(const FsrBridge::Frame& frame)
{
    uint32_t flags = FFX_UPSCALE_ENABLE_NON_LINEAR_COLORSPACE;
    if (frame.depthInverted)
    {
        flags |= FFX_UPSCALE_ENABLE_DEPTH_INVERTED;
    }
    if (UsesDebug(frame))
    {
        flags |= FFX_UPSCALE_ENABLE_DEBUG_CHECKING | FFX_UPSCALE_ENABLE_DEBUG_VISUALIZATION;
    }
    return flags;
}

uint32_t DispatchFlags(const FsrBridge::Frame& frame)
{
    uint32_t flags = frame.srgbColor ? FFX_UPSCALE_FLAG_NON_LINEAR_COLOR_SRGB : 0;
    if (UsesDebug(frame))
    {
        flags |= FFX_UPSCALE_FLAG_DRAW_DEBUG_VIEW;
    }
    return flags;
}

bool EnsureContext(const FsrBridge::Frame& frame, bool sizeChanged)
{
    CollectRetiredContexts();
    if (g.context && !sizeChanged && g.contextDepthInverted == frame.depthInverted
        && g.contextDebug == frame.debug && g.contextProviderMajor == frame.providerMajor)
    {
        return true;
    }
    if (g.context)
    {
        RetireContext(g.context);
        g.context = nullptr;
    }
    ffxCreateContextDescUpscale upscale{};
    upscale.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    // The game hands over tonemapped LDR color: no auto exposure (FSR then uses exposure 1).
    upscale.flags = CreateFlags(frame);
    upscale.maxRenderSize = {frame.renderWidth, frame.renderHeight};
    upscale.maxUpscaleSize = {frame.outputWidth, frame.outputHeight};
    upscale.fpMessage = &FfxMessage;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = g.device12.Get();
    upscale.header.pNext = &backend.header;
    ffxOverrideVersion version{};
    if (const uint64_t id = ChooseProvider(frame.providerMajor))
    {
        version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        version.versionId = id;
        backend.header.pNext = &version.header;
    }
    if (g.fn.CreateContext(&g.context, &upscale.header, nullptr) != FFX_API_RETURN_OK)
    {
        g.context = nullptr;
        return Fail("CreateContext with provider " + g.provider);
    }
    g.contextDepthInverted = frame.depthInverted;
    g.contextDebug = frame.debug;
    g.contextProviderMajor = frame.providerMajor;
    g.status = "FSR " + g.provider + " " + std::to_string(frame.renderWidth) + "x" + std::to_string(frame.renderHeight)
        + " -> " + std::to_string(frame.outputWidth) + "x" + std::to_string(frame.outputHeight);
    Log("FSR context created: " + g.status);
    return true;
}

void Transition(std::array<D3D12_RESOURCE_BARRIER, 4>& barriers, D3D12_RESOURCE_STATES from[4], D3D12_RESOURCE_STATES to[4])
{
    ID3D12Resource* resources[4] = {g.color.d3d12.Get(), g.depth.d3d12.Get(), g.motion.d3d12.Get(), g.output.d3d12.Get()};
    for (size_t i = 0; i < barriers.size(); ++i)
    {
        barriers[i] = {};
        barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[i].Transition.pResource = resources[i];
        barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[i].Transition.StateBefore = from[i];
        barriers[i].Transition.StateAfter = to[i];
    }
    g.list->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
}

ffxDispatchDescUpscale DispatchDesc(const FsrBridge::Frame& frame)
{
    ffxDispatchDescUpscale dispatch{};
    dispatch.header.type = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    dispatch.commandList = g.list.Get();
    dispatch.color = ffxApiGetResourceDX12(g.color.d3d12.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    dispatch.depth = ffxApiGetResourceDX12(g.depth.d3d12.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    dispatch.motionVectors = ffxApiGetResourceDX12(g.motion.d3d12.Get(), FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    dispatch.output = ffxApiGetResourceDX12(g.output.d3d12.Get(), FFX_API_RESOURCE_STATE_UNORDERED_ACCESS);
    dispatch.jitterOffset = {frame.jitterX, frame.jitterY};
    dispatch.motionVectorScale = {1.0f, 1.0f};
    dispatch.renderSize = {frame.renderWidth, frame.renderHeight};
    dispatch.upscaleSize = {frame.outputWidth, frame.outputHeight};
    dispatch.frameTimeDelta = frame.frameMs;
    dispatch.preExposure = 1.0f;
    dispatch.reset = frame.reset;
    dispatch.cameraNear = frame.nearZ;
    dispatch.cameraFar = frame.farZ;
    dispatch.cameraFovAngleVertical = frame.fovY;
    dispatch.viewSpaceToMetersFactor = kMetersPerUnit;
    dispatch.enableSharpening = frame.sharpness > 0.0f;
    dispatch.sharpness = frame.sharpness;
    dispatch.flags = DispatchFlags(frame);
    return dispatch;
}

bool RecordDispatch(const FsrBridge::Frame& frame)
{
    const UINT slot = g.frameIndex % kFramesInFlight;
    if (!WaitForGpu(g.allocatorFence[slot]))
    {
        return false;
    }
    g.allocators[slot]->Reset();
    g.list->Reset(g.allocators[slot].Get(), nullptr);
    constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    D3D12_RESOURCE_STATES common[4] = {D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COMMON};
    D3D12_RESOURCE_STATES working[4] = {read, read, read, D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
    std::array<D3D12_RESOURCE_BARRIER, 4> barriers{};
    Transition(barriers, common, working);
    ffxDispatchDescUpscale dispatch = DispatchDesc(frame);
    const ffxReturnCode_t result = g.fn.Dispatch(&g.context, &dispatch.header);
    Transition(barriers, working, common);
    g.list->Close();
    if (result != FFX_API_RETURN_OK)
    {
        return Fail("Dispatch returned " + std::to_string(result));
    }
    ID3D12CommandList* lists[] = {g.list.Get()};
    g.queue->ExecuteCommandLists(1, lists);
    return true;
}

bool RunOnGpu(ID3D11DeviceContext* immediate, const FsrBridge::Frame& frame)
{
    immediate->CopyResource(g.color.d3d11.Get(), frame.color);
    immediate->CopyResource(g.depth.d3d11.Get(), frame.depth);
    immediate->CopyResource(g.motion.d3d11.Get(), frame.motion);
    if (frame.fgMotion && g.fgMotion.d3d11.Get())
    {
        immediate->CopyResource(g.fgMotion.d3d11.Get(), frame.fgMotion);
    }
    g.context11->Signal(g.fence11.Get(), ++g.fenceValue);
    immediate->Flush();
    g.queue->Wait(g.fence12.Get(), g.fenceValue);
    if (g.nr && g.nrState(g.nr) == ACU_NR_READY && NrWatchdogAllowsRun() && g.nr)
    {
        AcuNrFrame nrFrame{};
        nrFrame.size = sizeof(nrFrame);
        nrFrame.motionScaleX = 1.0f / frame.renderWidth;
        nrFrame.motionScaleY = 1.0f / frame.renderHeight;
        nrFrame.depthInverted = frame.depthInverted ? 1 : 0;
        nrFrame.reset = frame.reset ? 1 : 0;
        nrFrame.intensity = frame.neuralIntensity;
        nrFrame.jitterX = frame.nrJitterX;
        nrFrame.jitterY = frame.nrJitterY;
        nrFrame.reject = frame.neuralReject;
        nrFrame.temporal = frame.neuralTemporal;
        g.nrRun(g.nr, &nrFrame);
    }
    if (!RecordDispatch(frame))
    {
        return false;
    }
    if (FAILED(g.queue->Signal(g.fence12.Get(), ++g.fenceValue)))
    {
        return Fail("fence signal failure");
    }
    g.allocatorFence[g.frameIndex % kFramesInFlight] = g.fenceValue;
    ++g.frameIndex;
    g.context11->Wait(g.fence11.Get(), g.fenceValue);
    immediate->CopyResource(frame.output, g.output.d3d11.Get());
    return true;
}
}

namespace FsrBridge
{
bool Evaluate(ID3D11DeviceContext* immediate, const Frame& frame)
{
    if (!Initialize(immediate))
    {
        return false;
    }
    const bool sizeChanged = g.renderWidth != frame.renderWidth || g.outputWidth != frame.outputWidth
        || g.renderHeight != frame.renderHeight || g.outputHeight != frame.outputHeight;
    if (!EnsureTextures(frame))
    {
        return false;
    }
    EnsureNeural(frame);
    if (!EnsureContext(frame, sizeChanged) || !RunOnGpu(immediate, frame))
    {
        return false;
    }
    std::lock_guard lock(g.frameMutex);
    g.lastFrame = frame;
    ++g.evaluatedFrames;
    return true;
}

std::optional<Shared> SharedState()
{
    std::lock_guard lock(g.frameMutex);
    // The D3D12 resources and lastFrame only exist after the first good Evaluate.
    if (!g.initialized || g.failed || g.evaluatedFrames == 0)
    {
        return std::nullopt;
    }
    Shared shared;
    shared.device = g.device12.Get();
    shared.queue = g.queue.Get();
    shared.fn = &g.fn;
    shared.depth = g.depth.d3d12.Get();
    shared.motion = g.motion.d3d12.Get();
    const bool fgCopied = g.lastFrame.fgMotion && g.fgMotion.d3d12.Get();
    shared.fgMotion = fgCopied ? g.fgMotion.d3d12.Get() : g.motion.d3d12.Get();
    shared.output = g.output.d3d12.Get();
    shared.lastFrame = g.lastFrame;
    shared.evaluatedFrames = g.evaluatedFrames;
    return shared;
}

std::string Status()
{
    const bool paused = g.nr && NrWatchdog::IsPaused(g.nrWatchdog, NowSeconds());
    const std::string nr = paused ? g.nrPauseNote
        : (g.nr ? g.nrStatus(g.nr) : g.nrProblem.empty() ? "apagado" : g.nrProblem);
    return g.status + " | NR: " + nr;
}
}
