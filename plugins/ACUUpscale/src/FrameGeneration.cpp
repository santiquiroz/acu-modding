#include "pch.h"

#include "FrameGeneration.h"

#include "PluginRuntime.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdlib>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using Microsoft::WRL::ComPtr;

#include <ffx_api.h>
// ffx_api_loader.h only compiles its GetProcAddress body when MSBuild's _WINDOWS is defined.
#ifndef _WINDOWS
#define _WINDOWS
#endif
#include <ffx_api_loader.h>
#include <ffx_api_types.h>
#include <dx12/ffx_api_dx12.h>
#include "../../../third_party/fidelityfx-sdk-2.3.0/framegeneration/include/ffx_framegeneration.h"
#include "../../../third_party/fidelityfx-sdk-2.3.0/framegeneration/include/dx12/ffx_api_framegeneration_dx12.h"

namespace
{
struct Provider
{
    uint64_t id;
    std::string name;
    int major;
};

std::mutex g_mutex;
std::mutex g_dispatchMutex;  // Prepare vs the Present-time callback, never the reverse (see DispatchCallback)
const ffxFunctions* g_fn = nullptr;
ffxContext g_swapchainContext = nullptr;
ffxContext g_context = nullptr;
IDXGISwapChain4* g_swapchain = nullptr;
DXGI_SWAP_CHAIN_DESC1 g_swapDesc{};  // FFX keeps the desc pointer until the swapchain context is destroyed
std::vector<Provider> g_providers;
bool g_queriedProviders = false;
std::string g_provider;
uint32_t g_renderWidth = 0;
uint32_t g_renderHeight = 0;
uint32_t g_displayWidth = 0;
uint32_t g_displayHeight = 0;
DXGI_FORMAT g_backBufferFormat = DXGI_FORMAT_UNKNOWN;
ComPtr<ID3D12Fence> g_fence;
uint64_t g_lastSubmitted = 0;
std::vector<std::pair<uint64_t, ffxContext>> g_retiredContexts;
bool g_failed = false;
std::string g_failReason;
bool g_errorLogged = false;

int MajorVersion(const std::string& name)
{
    for (size_t i = 0; i < name.size(); ++i)
    {
        if (name[i] >= '0' && name[i] <= '9')
        {
            return std::atoi(name.c_str() + i);
        }
    }
    return -1;
}

bool Fail(const std::string& why)
{
    if (!g_failed)
    {
        Log("frame generation off (" + why + ")");
    }
    g_failed = true;
    g_failReason = why;
    return false;
}

void ClearFailure()
{
    g_failed = false;
    g_failReason.clear();
    g_errorLogged = false;
}

void LogOnce(const std::string& line)
{
    if (!g_errorLogged)
    {
        g_errorLogged = true;
        Log(line);
    }
}

bool QueryProviders(const FsrBridge::Shared& shared)
{
    if (g_queriedProviders)
    {
        return !g_providers.empty();
    }
    g_queriedProviders = true;
    uint64_t count = 0;
    ffxQueryDescGetVersions query{};
    query.header.type = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    query.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    query.device = shared.device;
    query.outputCount = &count;
    if (!shared.fn->Query || shared.fn->Query(nullptr, &query.header) != FFX_API_RETURN_OK || count == 0)
    {
        return Fail("no frame generation providers (is amd_fidelityfx_framegeneration_dx12.dll next to the loader?)");
    }
    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    query.versionIds = ids.data();
    query.versionNames = names.data();
    if (shared.fn->Query(nullptr, &query.header) != FFX_API_RETURN_OK)
    {
        return Fail("frame generation provider query");
    }
    for (uint64_t i = 0; i < count; ++i)
    {
        const std::string providerName = names[i] ? names[i] : "";
        g_providers.push_back({ids[i], providerName, MajorVersion(providerName)});
        Log("frame generation provider: " + g_providers.back().name);
    }
    return true;
}

bool SwapchainDesc(DXGI_SWAP_CHAIN_DESC1& desc)
{
    return g_swapchain && SUCCEEDED(g_swapchain->GetDesc1(&desc));
}

bool CreateFgContext(const FsrBridge::Shared& shared, const DXGI_SWAP_CHAIN_DESC1& desc, uint64_t versionId)
{
    ffxCreateContextDescFrameGeneration create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    create.flags = shared.lastFrame.depthInverted ? FFX_FRAMEGENERATION_ENABLE_DEPTH_INVERTED : 0u;
    create.displaySize = {desc.Width, desc.Height};
    create.maxRenderSize = {shared.lastFrame.renderWidth, shared.lastFrame.renderHeight};
    create.backBufferFormat = ffxApiGetSurfaceFormatDX12(desc.Format);
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = shared.device;
    create.header.pNext = &backend.header;
    ffxOverrideVersion version{};
    if (versionId != 0)
    {
        version.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
        version.versionId = versionId;
        backend.header.pNext = &version.header;
    }
    return g_fn->CreateContext(&g_context, &create.header, nullptr) == FFX_API_RETURN_OK && g_context;
}

uint64_t ChooseProvider(std::string& name)
{
    uint64_t chosen = 0;
    int bestMajor = 0;
    for (const Provider& provider : g_providers)
    {
        if (provider.major > bestMajor)
        {
            bestMajor = provider.major;
            chosen = provider.id;
            name = provider.name;
        }
    }
    return chosen;
}

uint64_t FallbackProviderId(std::string& name, uint64_t failedId)
{
    for (const Provider& provider : g_providers)
    {
        if (provider.major == 3 && provider.id != failedId)
        {
            name = provider.name;
            return provider.id;
        }
    }
    return 0;
}

void RefreshProviderName()
{
    ffxQueryGetProviderVersion info{};
    info.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    if (g_fn->Query(&g_context, &info.header) == FFX_API_RETURN_OK && info.versionName)
    {
        g_provider = info.versionName;
    }
    else if (g_provider.empty())
    {
        g_provider = "unknown";
    }
}

ffxReturnCode_t DispatchCallback(ffxDispatchDescFrameGeneration* desc, void* /*user*/)
{
    // Own mutex: the FFX Present holds its swapchain lock while calling back, so this must never
    // take g_mutex (which Configure holds while FFX may be inside that same Present).
    std::lock_guard dispatchLock(g_dispatchMutex);
    if (!desc || !g_context || !g_fn || !g_fn->Dispatch)
    {
        return FFX_API_RETURN_ERROR;
    }
    return g_fn->Dispatch(&g_context, &desc->header);
}

void DisableInSwapchain(uint64_t frameId, uint32_t displayWidth, uint32_t displayHeight)
{
    if (!g_context || !g_swapchain || !g_fn || !g_fn->Configure)
    {
        return;
    }
    ffxConfigureDescFrameGeneration configure{};
    configure.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    configure.swapChain = g_swapchain;
    configure.frameGenerationCallback = &DispatchCallback;
    configure.frameGenerationEnabled = false;
    configure.allowAsyncWorkloads = false;
    configure.generationRect = {0, 0, static_cast<int32_t>(displayWidth), static_cast<int32_t>(displayHeight)};
    configure.frameID = frameId;
    g_fn->Configure(&g_context, &configure.header);
}

void CollectRetired(bool force)
{
    if (g_retiredContexts.empty() || !g_fn || !g_fn->DestroyContext)
    {
        return;
    }
    if (g_fence && g_fence->GetCompletedValue() == UINT64_MAX)
    {
        return;
    }
    const uint64_t completed = g_fence ? g_fence->GetCompletedValue() : 0;
    for (auto it = g_retiredContexts.begin(); it != g_retiredContexts.end();)
    {
        if (force || it->first <= completed)
        {
            g_fn->DestroyContext(&it->second, nullptr);
            it = g_retiredContexts.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void RetireFgContext()
{
    if (!g_context)
    {
        return;
    }
    DisableInSwapchain(0, g_displayWidth, g_displayHeight);
    if (g_fence && g_fence->GetCompletedValue() != UINT64_MAX)
    {
        g_retiredContexts.emplace_back(g_lastSubmitted, g_context);
    }
    g_context = nullptr;
    g_renderWidth = 0;
    g_renderHeight = 0;
    g_displayWidth = 0;
    g_displayHeight = 0;
    g_backBufferFormat = DXGI_FORMAT_UNKNOWN;
}

void DestroyContexts()
{
    RetireFgContext();
    CollectRetired(true);
    if (g_swapchainContext && g_fn && g_fn->DestroyContext)
    {
        g_fn->DestroyContext(&g_swapchainContext, nullptr);
    }
    g_swapchainContext = nullptr;
    if (g_swapchain)
    {
        g_swapchain->Release();
        g_swapchain = nullptr;
    }
}

bool EnsureContext(const FsrBridge::Shared& shared)
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (!SwapchainDesc(desc) || desc.Width == 0 || desc.Height == 0)
    {
        return false;
    }
    const uint32_t renderWidth = shared.lastFrame.renderWidth;
    const uint32_t renderHeight = shared.lastFrame.renderHeight;
    CollectRetired(false);
    if (g_context && renderWidth == g_renderWidth && renderHeight == g_renderHeight
        && desc.Width == g_displayWidth && desc.Height == g_displayHeight && desc.Format == g_backBufferFormat)
    {
        return true;
    }
    RetireFgContext();
    if (renderWidth == 0 || renderHeight == 0)
    {
        return false;
    }
    std::string chosenName;
    const uint64_t chosenId = ChooseProvider(chosenName);
    if (chosenId == 0 || !CreateFgContext(shared, desc, chosenId))
    {
        std::string fallbackName;
        const uint64_t fallbackId = FallbackProviderId(fallbackName, chosenId);
        if (fallbackId == 0 || !CreateFgContext(shared, desc, fallbackId))
        {
            return Fail("frame generation context creation");
        }
        Log("frame generation: provider '" + chosenName + "' failed, using '" + fallbackName + "'");
        g_provider = fallbackName;
    }
    else
    {
        g_provider = chosenName;
    }
    g_renderWidth = renderWidth;
    g_renderHeight = renderHeight;
    g_displayWidth = desc.Width;
    g_displayHeight = desc.Height;
    g_backBufferFormat = desc.Format;
    RefreshProviderName();
    ClearFailure();
    Log("frame generation on: provider '" + g_provider + "', render " + std::to_string(renderWidth) + "x"
        + std::to_string(renderHeight) + ", display " + std::to_string(desc.Width) + "x" + std::to_string(desc.Height));
    return true;
}

void Transition(ID3D12GraphicsCommandList* list, ID3D12Resource* inputs[2], D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER barriers[2]{};
    for (int i = 0; i < 2; ++i)
    {
        barriers[i].Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barriers[i].Transition.pResource = inputs[i];
        barriers[i].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        barriers[i].Transition.StateBefore = before;
        barriers[i].Transition.StateAfter = after;
    }
    list->ResourceBarrier(2, barriers);
}

ffxDispatchDescFrameGenerationPrepareV2 PrepareDesc(ID3D12GraphicsCommandList* list,
    const FsrBridge::Shared& shared, uint64_t frameId)
{
    const FsrBridge::Frame& frame = shared.lastFrame;
    ffxDispatchDescFrameGenerationPrepareV2 prepare{};
    prepare.header.type = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prepare.frameID = frameId;
    prepare.commandList = list;
    prepare.renderSize = {frame.renderWidth, frame.renderHeight};
    prepare.jitterOffset = {frame.jitterX, frame.jitterY};
    prepare.motionVectorScale = {1.0f, 1.0f};
    prepare.frameTimeDelta = frame.frameMs;
    prepare.reset = frame.reset;
    prepare.cameraNear = frame.nearZ;
    prepare.cameraFar = frame.farZ;
    prepare.cameraFovAngleVertical = frame.fovY;
    prepare.cameraPosition[0] = frame.camera.position[0];
    prepare.cameraPosition[1] = frame.camera.position[1];
    prepare.cameraPosition[2] = frame.camera.position[2];
    prepare.cameraUp[0] = frame.camera.up[0];
    prepare.cameraUp[1] = frame.camera.up[1];
    prepare.cameraUp[2] = frame.camera.up[2];
    prepare.cameraRight[0] = frame.camera.right[0];
    prepare.cameraRight[1] = frame.camera.right[1];
    prepare.cameraRight[2] = frame.camera.right[2];
    prepare.cameraForward[0] = frame.camera.forward[0];
    prepare.cameraForward[1] = frame.camera.forward[1];
    prepare.cameraForward[2] = frame.camera.forward[2];
    prepare.viewSpaceToMetersFactor = 1.0f;
    prepare.depth = ffxApiGetResourceDX12(shared.depth, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    prepare.motionVectors = ffxApiGetResourceDX12(shared.fgMotion, FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ);
    return prepare;
}
}

namespace FrameGeneration
{
IDXGISwapChain4* CreateSwapchain(const FsrBridge::Shared& shared, IDXGIFactory2* factory, HWND hwnd,
    const DXGI_SWAP_CHAIN_DESC1& desc, ID3D12Fence* fence)
{
    std::lock_guard lock(g_mutex);
    DestroyContexts();
    g_provider.clear();
    g_fence = fence;
    g_lastSubmitted = 0;
    if (!shared.device || !shared.queue || !shared.fn || !factory || !hwnd)
    {
        Fail("frame generation swapchain: bad parameters");
        return nullptr;
    }
    g_fn = shared.fn;
    if (!g_fn->CreateContext || !g_fn->DestroyContext || !g_fn->Configure || !g_fn->Dispatch || !g_fn->Query)
    {
        Fail("frame generation swapchain: loader exports missing");
        return nullptr;
    }
    g_swapDesc = desc;
    ffxCreateBackendDX12Desc backend{};
    backend.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_DX12;
    backend.device = shared.device;
    ffxCreateContextDescFrameGenerationSwapChainForHwndDX12 create{};
    create.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_FOR_HWND_DX12;
    create.header.pNext = &backend.header;
    create.hwnd = hwnd;
    create.desc = &g_swapDesc;
    create.fullscreenDesc = nullptr;
    create.dxgiFactory = factory;
    create.gameQueue = shared.queue;
    IDXGISwapChain4* created = nullptr;
    create.swapchain = &created;
    if (g_fn->CreateContext(&g_swapchainContext, &create.header, nullptr) != FFX_API_RETURN_OK
        || !g_swapchainContext || !created)
    {
        if (g_swapchainContext && g_fn->DestroyContext)
        {
            g_fn->DestroyContext(&g_swapchainContext, nullptr);
        }
        g_swapchainContext = nullptr;
        if (created)
        {
            created->Release();
        }
        Fail("frame generation swapchain creation");
        return nullptr;
    }
    g_swapchain = created;
    ClearFailure();
    Log("frame generation swapchain on " + std::to_string(desc.Width) + "x" + std::to_string(desc.Height));
    return created;
}

bool Prepare(ID3D12GraphicsCommandList* list, const FsrBridge::Shared& shared, uint64_t frameId)
{
    std::lock_guard lock(g_mutex);
    CollectRetired(false);
    if (!list || !shared.device || !shared.fn || !shared.depth || !shared.fgMotion || !shared.output)
    {
        return false;
    }
    g_fn = shared.fn;
    if (!QueryProviders(shared) || !EnsureContext(shared))
    {
        return false;
    }
    constexpr auto read = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    ID3D12Resource* inputs[2] = {shared.depth, shared.fgMotion};
    Transition(list, inputs, D3D12_RESOURCE_STATE_COMMON, read);
    ffxDispatchDescFrameGenerationPrepareV2 prepare = PrepareDesc(list, shared, frameId);
    ffxReturnCode_t result = FFX_API_RETURN_ERROR;
    {
        std::lock_guard dispatchLock(g_dispatchMutex);
        result = g_fn->Dispatch(&g_context, &prepare.header);
    }
    Transition(list, inputs, read, D3D12_RESOURCE_STATE_COMMON);
    if (result != FFX_API_RETURN_OK)
    {
        LogOnce("frame generation prepare failed (" + std::to_string(result) + ")");
        return false;
    }
    ClearFailure();
    return true;
}

void Configure(uint64_t frameId, bool prepared, ID3D12Resource* hudless)
{
    std::lock_guard lock(g_mutex);
    DXGI_SWAP_CHAIN_DESC1 desc{};
    if (!g_context || !g_fn || !g_fn->Configure || !SwapchainDesc(desc))
    {
        return;
    }
    ffxConfigureDescFrameGeneration configure{};
    configure.header.type = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    configure.swapChain = g_swapchain;
    configure.frameGenerationCallback = &DispatchCallback;
    configure.frameGenerationEnabled = prepared;
    configure.allowAsyncWorkloads = false;
    configure.generationRect = {0, 0, static_cast<int32_t>(desc.Width), static_cast<int32_t>(desc.Height)};
    configure.frameID = frameId;
    if (prepared && hudless)
    {
        configure.HUDLessColor = ffxApiGetResourceDX12(hudless, FFX_API_RESOURCE_STATE_COMMON);
    }
    if (g_fn->Configure(&g_context, &configure.header) != FFX_API_RETURN_OK)
    {
        LogOnce("frame generation configure failed");
    }
}

void Destroy()
{
    std::lock_guard lock(g_mutex);
    DestroyContexts();
    g_provider.clear();
}

std::string Status()
{
    std::lock_guard lock(g_mutex);
    if (g_failed)
    {
        return "failed: " + g_failReason;
    }
    if (!g_provider.empty())
    {
        return g_provider;
    }
    return "initializing";
}

void Submitted(uint64_t fenceValue)
{
    std::lock_guard lock(g_mutex);
    g_lastSubmitted = fenceValue;
}
}
