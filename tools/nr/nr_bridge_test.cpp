#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <math.h>

#include <chrono>
#include <string>
#include <vector>

#include "acu_nr_bridge.h"

static ID3D12Device* g_device = nullptr;
static ID3D12CommandQueue* g_queue = nullptr;
static ID3D12CommandAllocator* g_alloc = nullptr;
static ID3D12GraphicsCommandList* g_list = nullptr;
static ID3D12Fence* g_fence = nullptr;
static UINT64 g_fenceValue = 0;
static HANDLE g_fenceEvent = nullptr;
static uint32_t g_width = 0;
static uint32_t g_height = 0;
static AcuNr* g_nr = nullptr;
static AcuNrCreateFn g_create = nullptr;
static AcuNrStateFn g_state = nullptr;
static AcuNrStatusFn g_status = nullptr;
static AcuNrRunFn g_run = nullptr;
static AcuNrDestroyFn g_destroy = nullptr;

static void Fail(const char* msg)
{
    fprintf(stderr, "error: %s\n", msg);
    exit(1);
}

static void Check(HRESULT hr, const char* call)
{
    if (FAILED(hr)) {
        fprintf(stderr, "%s failed: 0x%08lX\n", call, (unsigned long)hr);
        exit(2);
    }
}

static void WaitIdle()
{
    Check(g_queue->Signal(g_fence, ++g_fenceValue), "Signal(fence)");
    if (g_fence->GetCompletedValue() < g_fenceValue) {
        Check(g_fence->SetEventOnCompletion(g_fenceValue, g_fenceEvent), "SetEventOnCompletion");
        WaitForSingleObject(g_fenceEvent, INFINITE);
    }
}

static std::wstring Widen(const char* s)
{
    int n = MultiByteToWideChar(CP_ACP, 0, s, -1, nullptr, 0);
    if (n <= 0)
        Fail("MultiByteToWideChar");
    std::wstring w;
    w.resize((size_t)n);
    MultiByteToWideChar(CP_ACP, 0, s, -1, w.data(), n);
    w.resize((size_t)n - 1);
    return w;
}

static void InitD3D()
{
    IDXGIFactory6* factory = nullptr;
    Check(CreateDXGIFactory1(IID_IDXGIFactory6, (void**)&factory), "CreateDXGIFactory1");
    IDXGIAdapter1* adapter = nullptr;
    // NR_TEST_ADAPTER=<i>: DXGI adapter i, to reproduce a game whose device sits on another LUID of the same GPU.
    if (const char* index = getenv("NR_TEST_ADAPTER"))
        Check(factory->EnumAdapters1(UINT(atoi(index)), &adapter), "EnumAdapters1");
    else
        Check(factory->EnumAdapterByGpuPreference(0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_IDXGIAdapter1,
            (void**)&adapter),
            "EnumAdapterByGpuPreference");
    DXGI_ADAPTER_DESC1 desc = {};
    Check(adapter->GetDesc1(&desc), "GetDesc1");
    wprintf(L"adapter: %s\n", desc.Description);
    fflush(stdout);
    Check(D3D12CreateDevice(adapter, D3D_FEATURE_LEVEL_11_0, IID_ID3D12Device, (void**)&g_device),
        "D3D12CreateDevice");
    adapter->Release();
    factory->Release();
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    Check(g_device->CreateCommandQueue(&qd, IID_ID3D12CommandQueue, (void**)&g_queue), "CreateCommandQueue");
    Check(g_device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_ID3D12CommandAllocator,
        (void**)&g_alloc),
        "CreateCommandAllocator");
    Check(g_device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc, nullptr,
        IID_ID3D12GraphicsCommandList, (void**)&g_list),
        "CreateCommandList");
    Check(g_list->Close(), "Close(list)");
    Check(g_device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_ID3D12Fence, (void**)&g_fence), "CreateFence");
    g_fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!g_fenceEvent)
        Fail("CreateEvent");
}

static ID3D12Resource* CreateTexture(DXGI_FORMAT format, D3D12_RESOURCE_FLAGS flags)
{
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    d.Width = g_width;
    d.Height = g_height;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = format;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    d.Flags = flags;
    ID3D12Resource* res = nullptr;
    Check(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_SHARED, &d, D3D12_RESOURCE_STATE_COMMON,
        nullptr, IID_ID3D12Resource, (void**)&res),
        "CreateCommittedResource(texture)");
    return res;
}

static void Barrier(ID3D12Resource* res, D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after)
{
    D3D12_RESOURCE_BARRIER b = {};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = res;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    g_list->ResourceBarrier(1, &b);
}

static void BeginList()
{
    Check(g_alloc->Reset(), "Reset(allocator)");
    Check(g_list->Reset(g_alloc, nullptr), "Reset(list)");
}

static void SubmitList()
{
    Check(g_list->Close(), "Close(list)");
    ID3D12CommandList* lists[1] = { g_list };
    g_queue->ExecuteCommandLists(1, lists);
    WaitIdle();
}

static void Footprints(ID3D12Resource* res, D3D12_PLACED_SUBRESOURCE_FOOTPRINT* fp, UINT* rows,
    UINT64* total)
{
    D3D12_RESOURCE_DESC d = res->GetDesc();
    UINT64 rowBytes = 0;
    g_device->GetCopyableFootprints(&d, 0, 1, 0, fp, rows, &rowBytes, total);
}

static ID3D12Resource* CreateBuffer(UINT64 bytes, D3D12_HEAP_TYPE heap, D3D12_RESOURCE_STATES state,
    const char* call)
{
    D3D12_HEAP_PROPERTIES hp = {};
    hp.Type = heap;
    D3D12_RESOURCE_DESC d = {};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = bytes;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    ID3D12Resource* buf = nullptr;
    Check(g_device->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &d, state, nullptr,
        IID_ID3D12Resource, (void**)&buf),
        call);
    return buf;
}

static void UploadTexture(ID3D12Resource* res, const uint8_t* src, size_t srcRowBytes)
{
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT rows = 0;
    UINT64 total = 0;
    Footprints(res, &fp, &rows, &total);
    ID3D12Resource* up = CreateBuffer(total, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
        "CreateCommittedResource(upload)");
    uint8_t* dst = nullptr;
    Check(up->Map(0, nullptr, (void**)&dst), "Map(upload)");
    for (UINT r = 0; r < rows; r++)
        memcpy(dst + fp.Offset + (size_t)r * fp.Footprint.RowPitch, src + (size_t)r * srcRowBytes,
            srcRowBytes);
    up->Unmap(0, nullptr);
    BeginList();
    Barrier(res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION d = {};
    d.pResource = res;
    d.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION s = {};
    s.pResource = up;
    s.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    s.PlacedFootprint = fp;
    g_list->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
    Barrier(res, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    SubmitList();
    up->Release();
}

static void ReadbackTexture(ID3D12Resource* res, uint8_t* dst, size_t dstRowBytes)
{
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT fp = {};
    UINT rows = 0;
    UINT64 total = 0;
    Footprints(res, &fp, &rows, &total);
    ID3D12Resource* rb = CreateBuffer(total, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
        "CreateCommittedResource(readback)");
    BeginList();
    Barrier(res, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    D3D12_TEXTURE_COPY_LOCATION d = {};
    d.pResource = rb;
    d.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    d.PlacedFootprint = fp;
    D3D12_TEXTURE_COPY_LOCATION s = {};
    s.pResource = res;
    s.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    g_list->CopyTextureRegion(&d, 0, 0, 0, &s, nullptr);
    Barrier(res, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    SubmitList();
    const uint8_t* src = nullptr;
    Check(rb->Map(0, nullptr, (void**)&src), "Map(readback)");
    for (UINT r = 0; r < rows; r++)
        memcpy(dst + (size_t)r * dstRowBytes, src + fp.Offset + (size_t)r * fp.Footprint.RowPitch,
            dstRowBytes);
    rb->Unmap(0, nullptr);
    rb->Release();
}

static std::vector<uint8_t> ReadFile(const char* path, size_t want)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f)
        Fail("open input file");
    std::vector<uint8_t> data(want);
    size_t got = fread(data.data(), 1, want, f);
    int end = fgetc(f);
    fclose(f);
    if (got != want || end != EOF)
        Fail("input file size mismatch");
    return data;
}

static void WriteFile(const char* path, const std::vector<uint8_t>& data)
{
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") != 0 || !f)
        Fail("open output file");
    size_t wrote = fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    if (wrote != data.size())
        Fail("write output file");
}

static HMODULE LoadBridge(const char* path)
{
    std::wstring w = Widen(path);
    HMODULE dll = LoadLibraryW(w.c_str());
    if (!dll) {
        fprintf(stderr, "LoadLibraryW failed: %lu\n", GetLastError());
        exit(1);
    }
    g_create = (AcuNrCreateFn)GetProcAddress(dll, "acu_nr_create");
    g_state = (AcuNrStateFn)GetProcAddress(dll, "acu_nr_state");
    g_status = (AcuNrStatusFn)GetProcAddress(dll, "acu_nr_status");
    g_run = (AcuNrRunFn)GetProcAddress(dll, "acu_nr_run");
    g_destroy = (AcuNrDestroyFn)GetProcAddress(dll, "acu_nr_destroy");
    if (!g_create || !g_state || !g_status || !g_run || !g_destroy)
        Fail("GetProcAddress bridge export");
    return dll;
}

static void WaitReady()
{
    const int total = 900 * 1000 / 200;
    for (int i = 0; i < total; i++) {
        int st = g_state(g_nr);
        if (st == ACU_NR_READY)
            return;
        if (st == ACU_NR_FAILED) {
            fprintf(stderr, "bridge failed: %s\n", g_status(g_nr));
            exit(3);
        }
        if (i % 50 == 0) {
            printf("%s\n", g_status(g_nr));
            fflush(stdout);
        }
        Sleep(200);
    }
    fprintf(stderr, "timeout: %s\n", g_status(g_nr));
    exit(4);
}

static void RunFrame(int reset, float intensity, float jitterX, float jitterY, float reject, float temporal)
{
    AcuNrFrame f = {};
    f.size = sizeof(f);
    f.motionScaleX = 1.0f / (float)g_width;
    f.motionScaleY = 1.0f / (float)g_height;
    f.depthInverted = 1;
    f.reset = reset;
    f.intensity = intensity;
    f.jitterX = jitterX;
    f.jitterY = jitterY;
    f.reject = reject;
    f.temporal = temporal;
    int r = g_run(g_nr, &f);
    WaitIdle();
    if (r != 1) {
        fprintf(stderr, "acu_nr_run failed: %s\n", g_status(g_nr));
        exit(5);
    }
}

struct HarnessResources
{
    HMODULE dll = nullptr;
    ID3D12Resource* colour = nullptr;
    ID3D12Resource* depth = nullptr;
    ID3D12Resource* motion = nullptr;
};

// NR_TEST_NET_ADAPTER=<i>: run the network on DXGI adapter i (the bridge's second-GPU relay).
static void SetNetworkAdapter(AcuNrConfig& cfg)
{
    const char* index = getenv("NR_TEST_NET_ADAPTER");
    if (!index)
        return;
    IDXGIFactory1* factory = nullptr;
    Check(CreateDXGIFactory1(IID_IDXGIFactory1, (void**)&factory), "CreateDXGIFactory1");
    IDXGIAdapter1* adapter = nullptr;
    Check(factory->EnumAdapters1(UINT(atoi(index)), &adapter), "EnumAdapters1(net)");
    DXGI_ADAPTER_DESC1 desc = {};
    Check(adapter->GetDesc1(&desc), "GetDesc1(net)");
    wprintf(L"network adapter: %s\n", desc.Description);
    fflush(stdout);
    cfg.networkLuidLow = desc.AdapterLuid.LowPart;
    cfg.networkLuidHigh = desc.AdapterLuid.HighPart;
    adapter->Release();
    factory->Release();
}

static HarnessResources CreateHarnessResources(const char* bridgePath, const char* root,
    int reuse, uint32_t netW, uint32_t netH, int network,
    const uint8_t* initialColour, const uint8_t* initialDepth,
    const uint8_t* initialMotion, size_t rowBytes)
{
    HarnessResources resources = {};
    InitD3D();
    resources.colour = CreateTexture(DXGI_FORMAT_R8G8B8A8_UNORM,
        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    resources.depth = CreateTexture(DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE);
    resources.motion = CreateTexture(DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE);
    if (initialColour) {
        UploadTexture(resources.colour, initialColour, rowBytes);
        UploadTexture(resources.depth, initialDepth, rowBytes);
        UploadTexture(resources.motion, initialMotion, rowBytes);
    }
    resources.dll = LoadBridge(bridgePath);
    std::wstring wideRoot = Widen(root);
    AcuNrConfig cfg = {};
    cfg.size = sizeof(cfg);
    cfg.root = wideRoot.c_str();
    cfg.logPath = L"nr_bridge_test.log";
    cfg.width = g_width;
    cfg.height = g_height;
    cfg.colour = resources.colour;
    cfg.depth = resources.depth;
    cfg.motion = resources.motion;
    cfg.reuseEvery = reuse;
    cfg.networkWidth = netW;
    cfg.networkHeight = netH;
    cfg.network = network;
    SetNetworkAdapter(cfg);
    g_nr = g_create(g_queue, &cfg);
    if (!g_nr)
        Fail("acu_nr_create returned null");
    return resources;
}

static void UsageStatic()
{
    fprintf(stderr, "usage: nr_bridge_test <bridge.dll> <root> <in.rgba8> <w> <h> <out.rgba8>"
        " [timed_frames=50] [reuse_every=0] [net=WxH]\n");
}

static void ReleaseResources(HMODULE dll, ID3D12Resource* colour, ID3D12Resource* depth,
    ID3D12Resource* motion)
{
    g_destroy(g_nr);
    g_nr = nullptr;
    FreeLibrary(dll);
    colour->Release();
    depth->Release();
    motion->Release();
    g_fence->Release();
    CloseHandle(g_fenceEvent);
    g_list->Release();
    g_alloc->Release();
    g_queue->Release();
    g_device->Release();
}

static int StaticMain(int argc, char** argv)
{
    if (argc < 7 || argc > 10) {
        UsageStatic();
        return 1;
    }
    g_width = (uint32_t)strtoul(argv[4], nullptr, 10);
    g_height = (uint32_t)strtoul(argv[5], nullptr, 10);
    int timed = argc >= 8 ? atoi(argv[7]) : 50;
    int reuse = argc >= 9 ? atoi(argv[8]) : 0;
    uint32_t netW = 0, netH = 0;
    if (argc >= 10 && sscanf(argv[9], "net=%ux%u", &netW, &netH) != 2) {
        fprintf(stderr, "usage: bad net=WxH\n");
        return 1;
    }
    if (g_width == 0 || g_height == 0 || timed < 0 || reuse < 0) {
        fprintf(stderr, "usage: bad width/height/timed_frames/reuse_every\n");
        return 1;
    }
    size_t rowBytes = (size_t)g_width * 4;
    size_t px = rowBytes * (size_t)g_height;
    std::vector<uint8_t> input = ReadFile(argv[3], px);
    std::vector<uint8_t> zeros(px, 0);

    HarnessResources resources = CreateHarnessResources(argv[1], argv[2], reuse, netW, netH, 0,
        input.data(), zeros.data(), zeros.data(), rowBytes);
    WaitReady();

    RunFrame(1, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
    while (std::chrono::steady_clock::now() < deadline) {
        UploadTexture(resources.colour, input.data(), rowBytes);
        RunFrame(0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    }
    UploadTexture(resources.colour, input.data(), rowBytes);
    RunFrame(0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
    std::vector<uint8_t> out(px);
    ReadbackTexture(resources.colour, out.data(), rowBytes);
    WriteFile(argv[6], out);

    double totalMs = 0.0;
    for (int i = 0; i < timed; i++) {
        auto t0 = std::chrono::steady_clock::now();
        RunFrame(0, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);
        auto t1 = std::chrono::steady_clock::now();
        totalMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
    }
    printf("frame_ms %.3f\n", timed > 0 ? totalMs / timed : 0.0);
    printf("%s\n", g_status(g_nr));
    fflush(stdout);

    ReleaseResources(resources.dll, resources.colour, resources.depth, resources.motion);
    return 0;
}

static void UsageSequence()
{
    fprintf(stderr, "usage: nr_bridge_test --seq <bridge.dll> <root> <dump_dir> <w> <h> <count>"
        " <out_dir> [key=value ...]\n");
}

static bool ParseInt(const char* text, int& value)
{
    char* end = nullptr;
    errno = 0;
    long parsed = strtol(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0' || parsed < INT32_MIN || parsed > INT32_MAX)
        return false;
    value = (int)parsed;
    return true;
}

static bool ParseFloat(const char* text, float& value)
{
    char* end = nullptr;
    errno = 0;
    float parsed = strtof(text, &end);
    if (errno != 0 || end == text || *end != '\0' || !isfinite(parsed))
        return false;
    value = parsed;
    return true;
}

static bool ParseNet(const char* text, uint32_t& width, uint32_t& height)
{
    unsigned int w = 0, h = 0;
    char tail = 0;
    if (sscanf(text, "%ux%u%c", &w, &h, &tail) != 2)
        return false;
    width = w;
    height = h;
    return true;
}

static std::string JoinPath(const char* dir, const char* name)
{
    std::string path(dir);
    if (!path.empty() && path.back() != '\\' && path.back() != '/')
        path.push_back('\\');
    path += name;
    return path;
}

static bool CreateOutputDir(const char* path)
{
    std::wstring w = Widen(path);
    if (CreateDirectoryW(w.c_str(), nullptr))
        return true;
    DWORD error = GetLastError();
    if (error == ERROR_ALREADY_EXISTS)
        return (GetFileAttributesW(w.c_str()) & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return false;
}

static bool ReadJitter(const char* dumpDir, int count, std::vector<float>& jitterX,
    std::vector<float>& jitterY)
{
    std::string path = JoinPath(dumpDir, "jitter.txt");
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "r") != 0 || !f) {
        fprintf(stderr, "error: missing jitter.txt\n");
        return false;
    }
    jitterX.assign((size_t)count, 0.0f);
    jitterY.assign((size_t)count, 0.0f);
    std::vector<uint8_t> seen((size_t)count, 0);
    int index = 0;
    float x = 0.0f, y = 0.0f;
    while (fscanf(f, "%d %f %f", &index, &x, &y) == 3) {
        if (index < 0 || index >= count) {
            fprintf(stderr, "error: jitter.txt line has bad frame index\n");
            fclose(f);
            return false;
        }
        if (seen[index]) {
            fprintf(stderr, "error: jitter.txt duplicate frame index\n");
            fclose(f);
            return false;
        }
        if (!isfinite(x) || !isfinite(y)) {
            fprintf(stderr, "error: jitter.txt has bad jitter value\n");
            fclose(f);
            return false;
        }
        seen[index] = 1;
        jitterX[index] = x;
        jitterY[index] = y;
    }
    fclose(f);
    for (int i = 0; i < count; i++) {
        if (!seen[i]) {
            fprintf(stderr, "error: missing jitter.txt line for frame %d\n", i);
            return false;
        }
    }
    return true;
}

struct SequenceOptions
{
    int reuse = 0;
    float reject = 1.0f;
    float temporal = 0.0f;
    float jit = 1.0f;
    int frameMs = 24;
    uint32_t netW = 0;
    uint32_t netH = 0;
    int network = 0;
    float intensity = 1.0f;
    bool seenReuse = false;
    bool seenReject = false;
    bool seenTemporal = false;
    bool seenJit = false;
    bool seenFrameMs = false;
    bool seenNet = false;
    bool seenNetwork = false;
    bool seenIntensity = false;
};

static bool ParseReuseOption(const char* value, SequenceOptions& options)
{
    if (options.seenReuse || !ParseInt(value, options.reuse) || options.reuse < 0)
        return false;
    options.seenReuse = true;
    return true;
}

static bool ParseRejectOption(const char* value, SequenceOptions& options)
{
    if (options.seenReject || !ParseFloat(value, options.reject) ||
        options.reject < 0.0f || options.reject > 4.0f)
        return false;
    options.seenReject = true;
    return true;
}

static bool ParseTemporalOption(const char* value, SequenceOptions& options)
{
    if (options.seenTemporal || !ParseFloat(value, options.temporal) ||
        options.temporal < 0.0f || options.temporal > 0.9f)
        return false;
    options.seenTemporal = true;
    return true;
}

static bool ParseJitOption(const char* value, SequenceOptions& options)
{
    if (options.seenJit || !ParseFloat(value, options.jit))
        return false;
    options.seenJit = true;
    return true;
}

static bool ParseFrameMsOption(const char* value, SequenceOptions& options)
{
    if (options.seenFrameMs || !ParseInt(value, options.frameMs) || options.frameMs < 0)
        return false;
    options.seenFrameMs = true;
    return true;
}

static bool ParseNetOption(const char* value, SequenceOptions& options)
{
    if (options.seenNet || !ParseNet(value, options.netW, options.netH))
        return false;
    options.seenNet = true;
    return true;
}

static bool ParseNetworkOption(const char* value, SequenceOptions& options)
{
    if (options.seenNetwork || !ParseInt(value, options.network) ||
        (options.network != 0 && options.network != 1))
        return false;
    options.seenNetwork = true;
    return true;
}

static bool ParseIntensityOption(const char* value, SequenceOptions& options)
{
    if (options.seenIntensity || !ParseFloat(value, options.intensity) ||
        options.intensity < 0.0f || options.intensity > 2.0f)
        return false;
    options.seenIntensity = true;
    return true;
}

static int ParseSequenceOptions(int argc, char** argv, int first, SequenceOptions& options)
{
    for (int i = first; i < argc; i++) {
        char* eq = strchr(argv[i], '=');
        if (!eq || eq == argv[i] || !eq[1]) {
            fprintf(stderr, "usage: unknown or bad key=value option: %s\n", argv[i]);
            return 1;
        }
        std::string key(argv[i], (size_t)(eq - argv[i]));
        const char* value = eq + 1;
        bool valid = false;
        if (key == "reuse")
            valid = ParseReuseOption(value, options);
        else if (key == "reject")
            valid = ParseRejectOption(value, options);
        else if (key == "temporal")
            valid = ParseTemporalOption(value, options);
        else if (key == "jit")
            valid = ParseJitOption(value, options);
        else if (key == "frame_ms")
            valid = ParseFrameMsOption(value, options);
        else if (key == "net")
            valid = ParseNetOption(value, options);
        else if (key == "network")
            valid = ParseNetworkOption(value, options);
        else if (key == "intensity")
            valid = ParseIntensityOption(value, options);
        else {
            fprintf(stderr, "usage: unknown key: %s\n", key.c_str());
            return 1;
        }
        if (!valid) {
            fprintf(stderr, "usage: bad %s value\n", key.c_str());
            return 1;
        }
    }
    return 0;
}

static bool ParseSequenceDimensions(char** argv, int& width, int& height, int& count)
{
    if (!ParseInt(argv[4], width) || !ParseInt(argv[5], height) || !ParseInt(argv[6], count) ||
        width <= 0 || height <= 0 || count < 0) {
        fprintf(stderr, "usage: bad width/height/count\n");
        return false;
    }
    g_width = (uint32_t)width;
    g_height = (uint32_t)height;
    return true;
}

static void ReadSequenceFrame(const char* dumpDir, int index, size_t px,
    std::vector<uint8_t>& input, std::vector<uint8_t>& motion, std::vector<uint8_t>& depth)
{
    char suffix[64];
    snprintf(suffix, sizeof(suffix), "ACUUpscale-frame-in%d.raw", index);
    input = ReadFile(JoinPath(dumpDir, suffix).c_str(), px);
    snprintf(suffix, sizeof(suffix), "ACUUpscale-frame-motion%d.raw", index);
    motion = ReadFile(JoinPath(dumpDir, suffix).c_str(), px);
    snprintf(suffix, sizeof(suffix), "ACUUpscale-frame-depth%d.raw", index);
    depth = ReadFile(JoinPath(dumpDir, suffix).c_str(), px);
}

static void UploadSequenceFrame(HarnessResources& resources, const std::vector<uint8_t>& input,
    const std::vector<uint8_t>& motion, const std::vector<uint8_t>& depth, size_t rowBytes)
{
    UploadTexture(resources.colour, input.data(), rowBytes);
    UploadTexture(resources.motion, motion.data(), rowBytes);
    UploadTexture(resources.depth, depth.data(), rowBytes);
}

static void WriteSequenceOutput(const char* outDir, int index,
    const std::vector<uint8_t>& output)
{
    char name[64];
    snprintf(name, sizeof(name), "out%d.raw", index);
    WriteFile(JoinPath(outDir, name).c_str(), output);
}

static void PrintSequenceFrame(int index, int frameMs,
    std::chrono::steady_clock::time_point start)
{
    double elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    if (elapsed < frameMs) {
        DWORD sleepMs = (DWORD)ceil((double)frameMs - elapsed);
        Sleep(sleepMs);
    }
    elapsed = std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
    printf("seq %d %.1f\n", index, elapsed);
    fflush(stdout);
}

static int SequenceMain(int argc, char** argv)
{
    if (argc < 8) {
        UsageSequence();
        return 1;
    }
    int width = 0, height = 0, count = 0;
    if (!ParseSequenceDimensions(argv, width, height, count))
        return 1;
    SequenceOptions options;
    if (ParseSequenceOptions(argc, argv, 8, options))
        return 1;

    std::vector<float> jitterX, jitterY;
    if (!ReadJitter(argv[3], count, jitterX, jitterY))
        return 1;
    if (!CreateOutputDir(argv[7])) {
        fprintf(stderr, "error: cannot create output directory: %s\n", argv[7]);
        return 1;
    }

    size_t rowBytes = (size_t)g_width * 4;
    size_t px = rowBytes * (size_t)g_height;
    HarnessResources resources = CreateHarnessResources(argv[1], argv[2], options.reuse,
        options.netW, options.netH, options.network, nullptr, nullptr, nullptr, 0);
    WaitReady();
    std::vector<uint8_t> out(px);
    for (int i = 0; i < count; i++) {
        auto start = std::chrono::steady_clock::now();
        std::vector<uint8_t> input, motion, depth;
        ReadSequenceFrame(argv[3], i, px, input, motion, depth);
        UploadSequenceFrame(resources, input, motion, depth, rowBytes);
        RunFrame(i == 0 ? 1 : 0, options.intensity, options.jit * jitterX[i],
            options.jit * jitterY[i], options.reject, options.temporal);
        ReadbackTexture(resources.colour, out.data(), rowBytes);
        WriteSequenceOutput(argv[7], i, out);
        PrintSequenceFrame(i, options.frameMs, start);
    }

    printf("%s\n", g_status(g_nr));
    fflush(stdout);
    ReleaseResources(resources.dll, resources.colour, resources.depth, resources.motion);
    return 0;
}

int main(int argc, char** argv)
{
    if (argc >= 2 && strcmp(argv[1], "--seq") == 0)
        return SequenceMain(argc - 1, argv + 1);
    return StaticMain(argc, argv);
}
