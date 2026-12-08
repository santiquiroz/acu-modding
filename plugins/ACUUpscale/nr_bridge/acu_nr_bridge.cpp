#define ACU_NR_BUILD
#include "acu_nr_bridge.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgiformat.h>
#include <dxgi1_4.h>
#include "nrvk.hpp"
#include "nr_runtime.hpp"
#include "apply_delta_spv.h"
#include "snapshot_spv.h"
#include "accumulate_spv.h"
#include "current_spv.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr VkFormat kColourFormat = VK_FORMAT_R8G8B8A8_UNORM;
constexpr VkFormat kDepthFormat = VK_FORMAT_R32_SFLOAT;
constexpr VkFormat kMotionFormat = VK_FORMAT_R16G16_SFLOAT;
constexpr VkFormat kNetColourFormat = VK_FORMAT_R32G32B32A32_SFLOAT;
constexpr VkFormat kAccFormat = VK_FORMAT_R32G32_SFLOAT;
constexpr VkFormat kEditFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
constexpr VkImageUsageFlags kColourUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
constexpr VkImageUsageFlags kAuxUsage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
constexpr VkImageUsageFlags kNetUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;

std::string to_utf8(const std::wstring& w) {
    if (w.empty())
        return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string s(size_t(n - 1), 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, s.data(), n, nullptr, nullptr);
    return s;
}

std::string timestamp_now() {
    std::time_t t = std::time(nullptr);
    std::tm* tm = std::localtime(&t);
    char b[32]{};
    if (tm)
        std::strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S", tm);
    return b;
}

void append_log(const std::wstring& path, const std::string& msg) {
    if (path.empty())
        return;
    std::string line = "[" + timestamp_now() + "] " + msg + "\n";
    HANDLE h =
        CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return;
    DWORD written = 0;
    WriteFile(h, line.data(), DWORD(line.size()), &written, nullptr);
    CloseHandle(h);
}

void close_handle(HANDLE& h) {
    if (h) {
        CloseHandle(h);
        h = nullptr;
    }
}

struct NetSize {
    uint32_t w = 0;
    uint32_t h = 0;
};

NetSize pick_network_size(uint32_t w, uint32_t h, uint32_t askW, uint32_t askH) {
    if (askW && askH)
        return NetSize{askW < w ? askW : w, askH < h ? askH : h};
    if (w <= 960)
        return NetSize{w, h};
    // ponytail: only 960x540 is verified byte-stable; other picks are unverified.
    uint64_t num = uint64_t(h) * 960;
    uint32_t netH = uint32_t((num + w) / (uint64_t(2) * w)) * 2; // h*960/w, nearest even
    if (netH > h)
        netH = h;
    netH &= ~1u;
    if (!netH)
        netH = h ? h : 2;
    return NetSize{960, netH};
}

constexpr uint32_t kConfigSizeBeforePriority = offsetof(AcuNrConfig, queuePriority);

// sizeof(AcuNrConfig) before networkLuidLow/High: the end of queuePriority rounded up to the struct's alignment.
constexpr uint32_t kConfigSizeBeforeNetworkLuid = uint32_t(
    (offsetof(AcuNrConfig, networkLuidLow) + alignof(AcuNrConfig) - 1) / alignof(AcuNrConfig) * alignof(AcuNrConfig));

bool config_size_supported(uint32_t size) {
    return size == sizeof(AcuNrConfig) || size == kConfigSizeBeforeNetworkLuid || size == kConfigSizeBeforePriority;
}

int32_t config_queue_priority(const AcuNrConfig* config) {
    return config->size >= kConfigSizeBeforeNetworkLuid ? config->queuePriority : 0;
}

LUID config_network_luid(const AcuNrConfig* config) {
    LUID luid{};
    if (config->size >= offsetof(AcuNrConfig, networkLuidHigh) + sizeof(config->networkLuidHigh)) {
        luid.LowPart = config->networkLuidLow;
        luid.HighPart = config->networkLuidHigh;
    }
    return luid;
}

bool luid_is_zero(const LUID& luid) {
    return luid.LowPart == 0 && luid.HighPart == 0;
}

bool same_luid(const LUID& a, const LUID& b) {
    return a.LowPart == b.LowPart && a.HighPart == b.HighPart;
}

bool force_relay_env() {
    const char* v = std::getenv("ACU_NR_FORCE_RELAY");
    return v && std::strcmp(v, "1") == 0;
}

std::string queue_priority_name(int32_t priority) {
    switch (priority) {
    case -1: return "off";
    case 1: return "low";
    case 2: return "medium";
    case 3: return "high";
    case 4: return "realtime";
    default: return "";
    }
}

}  // namespace

struct AcuNr {
    std::wstring root;
    std::wstring logPath;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t reuseEvery = 0;
    int network = 0;
    int32_t queuePriority = 0;
    uint32_t netW = 0;
    uint32_t netH = 0;
    nrvk::Context::Image out[2]{};
    nrvk::Context::Image in[2]{};
    nrvk::Context::Image cur{};
    nrvk::Context::Image snapDepth{};
    nrvk::Context::Image snapMotion{};
    nrvk::Context::Image acc[2][2]{};
    nrvk::Context::Image editHist[2]{};
    nrvk::Context::Image prevColour[2]{};
    int pp[2]{0, 0};
    VkImageView colourView = VK_NULL_HANDLE;
    VkImageView depthView = VK_NULL_HANDLE;
    VkImageView motionView = VK_NULL_HANDLE;
    VkSampler linearSampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout applySetLayout = VK_NULL_HANDLE;
    VkPipelineLayout applyPipelineLayout = VK_NULL_HANDLE;
    VkPipeline applyPipeline = VK_NULL_HANDLE;
    VkDescriptorSetLayout histSetLayout = VK_NULL_HANDLE;
    VkDescriptorSet histSet[2]{};
    int histIdx = 0;
    bool histValid = false;
    float prevJitterX = 0.0f;
    float prevJitterY = 0.0f;
    VkDescriptorSetLayout snapSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout snapPipelineLayout = VK_NULL_HANDLE;
    VkPipeline snapPipeline = VK_NULL_HANDLE;
    VkDescriptorSetLayout accSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout accPipelineLayout = VK_NULL_HANDLE;
    VkPipeline accPipeline = VK_NULL_HANDLE;
    VkDescriptorSetLayout currentSetLayout = VK_NULL_HANDLE;
    VkPipelineLayout currentPipelineLayout = VK_NULL_HANDLE;
    VkPipeline currentPipeline = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet applySet[2][2]{};
    VkDescriptorSet accSet[2][2]{};
    VkDescriptorSet snapSet[2][2]{};
    VkDescriptorSet currentSet = VK_NULL_HANDLE;
    int applied = -1;
    uint64_t appliedJob = 0;
    float slotJitterX[2] = {};
    float slotJitterY[2] = {};
    bool jobInFlight = false;
    int jobSlot = 0;
    uint64_t jobTarget = 0;
    bool jobDiscard = false;
    uint64_t jobLaunchFrame = 0;
    uint64_t lastLaunch = 0;
    bool needReset = true;
    uint64_t latSum = 0;
    uint64_t latCount = 0;
    ID3D12CommandQueue* queue = nullptr;
    ID3D12Fence* fence = nullptr;
    HANDLE fenceHandle = nullptr;
    uint64_t fenceValue = 0;
    LUID adapterLuid{};
    ID3D12Resource* callerColour = nullptr;
    ID3D12Resource* callerDepth = nullptr;
    ID3D12Resource* callerMotion = nullptr;
    ID3D12Resource* bridgeColour = nullptr;
    ID3D12Resource* bridgeDepth = nullptr;
    ID3D12Resource* bridgeMotion = nullptr;
    ID3D12CommandAllocator* copyAlloc[3]{};
    ID3D12GraphicsCommandList* copyIn = nullptr;
    ID3D12GraphicsCommandList* copyOut = nullptr;
    uint64_t copyValues[3]{};
    HANDLE colourHandle = nullptr;
    HANDLE depthHandle = nullptr;
    HANDLE motionHandle = nullptr;
    std::thread worker;
    std::atomic<int> state{ACU_NR_BUILDING};
    std::mutex finishMutex;
    bool finished = false;
    bool abandoned = false;
    std::chrono::steady_clock::time_point start = std::chrono::steady_clock::now();
    long long warmupSecs = 0;
    std::mutex statusMutex;
    std::string error;
    std::string statusText;
    nrvk::Context ctx;
    VkImage colourImage = VK_NULL_HANDLE;
    VkImage depthImage = VK_NULL_HANDLE;
    VkImage motionImage = VK_NULL_HANDLE;
    VkDeviceMemory colourMem = VK_NULL_HANDLE;
    VkDeviceMemory depthMem = VK_NULL_HANDLE;
    VkDeviceMemory motionMem = VK_NULL_HANDLE;
    VkSemaphore timeline = VK_NULL_HANDLE;
    VkSemaphore q0Timeline = VK_NULL_HANDLE;
    VkSemaphore jobTimeline = VK_NULL_HANDLE;
    uint64_t q0Value = 0;
    uint64_t jobValue = 0;
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmds[3]{};
    VkFence fences[3]{};
    VkCommandBuffer jobCmds[2]{};
    VkFence jobFences[2]{};
    uint64_t frames = 0;
    std::unique_ptr<nr::Runtime> runtime;
    LUID networkLuid{};
    bool relay = false;
    nrvk::Context netCtx;
    nrvk::Context::Image netColour{};
    nrvk::Context::Image netMotion{};
    nrvk::Context::Image netDepth{};
    struct StageBuf {
        VkBuffer handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void* mapped = nullptr;
        VkDeviceSize bytes = 0;
        bool coherent = false;
    };
    StageBuf upA{};
    StageBuf upB{};
    StageBuf downB{};
    StageBuf downA{};
    VkDeviceSize upColourBytes = 0;
    VkDeviceSize upMotionOff = 0;
    VkDeviceSize upMotionBytes = 0;
    VkDeviceSize upDepthOff = 0;
    VkDeviceSize upDepthBytes = 0;
    VkDeviceSize downColourBytes = 0;
    VkCommandPool relayNetPool = VK_NULL_HANDLE;
    VkCommandPool relayCtxPool = VK_NULL_HANDLE;
    VkCommandBuffer relayNetCmd = VK_NULL_HANDLE;
    VkCommandBuffer relayCtxCmd = VK_NULL_HANDLE;
    VkFence relayNetFence = VK_NULL_HANDLE;
    std::thread relayThread;
    std::mutex relayMutex;
    std::condition_variable relayCv;
    bool relayPending = false;
    bool relayStop = false;
    struct RelayJob {
        uint64_t q0Sig = 0;
        uint64_t jobSig = 0;
        int slot = 0;
        uint64_t fence = 0;
        bool reset = false;
        int32_t depthInverted = 0;
        float intensity = 1.0f;
    };
    RelayJob relayJob{};
    std::atomic<bool> relayFailed{false};
    std::string relayError;
    std::mutex submitMutex;
    std::atomic<float> netMs{0.0f};
    std::atomic<uint64_t> relayWallUs{0};
    std::atomic<uint64_t> relayWallCount{0};
};
namespace {

void fail_nr(AcuNr* nr, const std::string& what) {
    std::string msg = "error: " + what;
    {
        std::lock_guard<std::mutex> lk(nr->statusMutex);
        nr->error = msg;
    }
    append_log(nr->logPath, msg);
    nr->state.store(ACU_NR_FAILED);
}

std::string luid_hex(const uint8_t* luid) {
    char b[2 * VK_LUID_SIZE + 1]{};
    for (int i = 0; i < VK_LUID_SIZE; ++i)
        std::snprintf(b + 2 * i, 3, "%02x", luid[i]);
    return b;
}

struct PciId {
    UINT vendor = 0, device = 0;
};

struct VulkanGpu {
    std::string name;
    uint32_t vendor = 0, device = 0;
    int type = 0;
    bool hasLuid = false;
    uint8_t luid[VK_LUID_SIZE]{};
};

PciId dxgi_pci_id(const LUID& luid) {
    PciId id;
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return id;
    IDXGIAdapter1* adapter = nullptr;
    if (SUCCEEDED(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)))) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        id = {d.VendorId, d.DeviceId};
        adapter->Release();
    }
    factory->Release();
    return id;
}

VulkanGpu describe_gpu(VkPhysicalDevice device) {
    VkPhysicalDeviceIDProperties id{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &id;
    vkGetPhysicalDeviceProperties2(device, &p2);
    VulkanGpu gpu;
    gpu.name = p2.properties.deviceName;
    gpu.vendor = p2.properties.vendorID;
    gpu.device = p2.properties.deviceID;
    gpu.type = int(p2.properties.deviceType);
    gpu.hasLuid = id.deviceLUIDValid;
    std::memcpy(gpu.luid, id.deviceLUID, VK_LUID_SIZE);
    return gpu;
}

std::vector<VulkanGpu> list_vulkan_gpus() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_2;
    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS)
        return {};
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count);
    vkEnumeratePhysicalDevices(instance, &count, devices.data());
    std::vector<VulkanGpu> gpus;
    for (VkPhysicalDevice d : devices)
        gpus.push_back(describe_gpu(d));
    vkDestroyInstance(instance, nullptr);
    return gpus;
}

// The game's D3D12 device can sit on a second DXGI adapter of the same GPU (the Windows per-app GPU preference picks
// it) whose LUID Vulkan never lists; Vulkan on the listed twin imports its shared textures fine (harness: 103 dB).
const VulkanGpu* pick_vulkan_gpu(const std::vector<VulkanGpu>& gpus, const uint8_t* luid, PciId pci) {
    for (const VulkanGpu& g : gpus)
        if (g.hasLuid && std::memcmp(g.luid, luid, VK_LUID_SIZE) == 0)
            return &g;
    const VulkanGpu* twin = nullptr;
    for (const VulkanGpu& g : gpus) {
        if (!g.hasLuid || g.vendor != pci.vendor || g.device != pci.device)
            continue;
        if (twin)
            return nullptr;
        twin = &g;
    }
    return twin;
}

void log_dxgi_adapters(AcuNr* nr) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        char b[384]{};
        std::snprintf(b, sizeof b, "dxgi ve: %s vendor=%04x device=%04x flags=%u luid=%s", to_utf8(d.Description).c_str(),
            d.VendorId, d.DeviceId, d.Flags, luid_hex(reinterpret_cast<const uint8_t*>(&d.AdapterLuid)).c_str());
        append_log(nr->logPath, b);
        adapter->Release();
    }
    factory->Release();
}

// Diagnostic for a failed device pick: which GPUs this process's Vulkan loader shows, against the LUID asked for.
void log_vulkan_devices(AcuNr* nr, const std::vector<VulkanGpu>& gpus) {
    append_log(nr->logPath, "luid pedido: " + luid_hex(reinterpret_cast<const uint8_t*>(&nr->adapterLuid)));
    append_log(nr->logPath, "vulkan: " + std::to_string(gpus.size()) + " GPU");
    for (const VulkanGpu& g : gpus) {
        char b[384]{};
        std::snprintf(b, sizeof b, "vulkan ve: %s vendor=%04x device=%04x type=%d luid=%s", g.name.c_str(), g.vendor,
            g.device, g.type, g.hasLuid ? luid_hex(g.luid).c_str() : "(sin luid)");
        append_log(nr->logPath, b);
    }
    log_dxgi_adapters(nr);
}

// The LUID nrvk matches: the D3D12 adapter's own, or its PCI twin's when Vulkan does not list it.
void choose_vulkan_luid(AcuNr* nr, const std::vector<VulkanGpu>& gpus) {
    const uint8_t* asked = reinterpret_cast<const uint8_t*>(&nr->adapterLuid);
    const VulkanGpu* gpu = pick_vulkan_gpu(gpus, asked, dxgi_pci_id(nr->adapterLuid));
    const uint8_t* chosen = gpu ? gpu->luid : asked;
    if (std::memcmp(chosen, asked, VK_LUID_SIZE) != 0)
        append_log(nr->logPath, "luid " + luid_hex(asked) + " no está en Vulkan; uso " + gpu->name + " luid " +
            luid_hex(chosen) + " (mismo id PCI)");
    std::memcpy(nr->ctx.luid, chosen, VK_LUID_SIZE);
}

long long secs_since(const std::chrono::steady_clock::time_point& t) {
    return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - t).count();
}

// Import, acquire/release and Signal/Wait patterns from third_party/DLSSNR-RDNA3/windows/src/pe/nr_pe_bridge.cpp (MIT, reference).
void import_shared(nrvk::Context& ctx, PFN_vkGetMemoryWin32HandlePropertiesKHR getProps, HANDLE handle, uint32_t w,
    uint32_t h, VkFormat format, VkImageUsageFlags usage, VkImage* outImage, VkDeviceMemory* outMem) {
    VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
    ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.pNext = &ext;
    ci.imageType = VK_IMAGE_TYPE_2D;
    ci.format = format;
    ci.extent = {w, h, 1};
    ci.mipLevels = ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImage image = VK_NULL_HANDLE;
    if (vkCreateImage(ctx.device, &ci, nullptr, &image) != VK_SUCCESS)
        throw std::runtime_error("vkCreateImage failed for a shared image");
    VkMemoryWin32HandlePropertiesKHR hp{VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR};
    VkResult pr = getProps(ctx.device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT, handle, &hp);
    if (pr != VK_SUCCESS || !hp.memoryTypeBits) {
        vkDestroyImage(ctx.device, image, nullptr);
        throw std::runtime_error("the driver did not say which memory a shared image can use");
    }
    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(ctx.device, image, &req);
    uint32_t bits = req.memoryTypeBits & hp.memoryTypeBits;
    uint32_t type = ctx.mem.memoryTypeCount;
    for (uint32_t i = 0; i < ctx.mem.memoryTypeCount && type == ctx.mem.memoryTypeCount; ++i)
        if ((bits & (1u << i)) && (ctx.mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT))
            type = i;
    for (uint32_t i = 0; i < ctx.mem.memoryTypeCount && type == ctx.mem.memoryTypeCount; ++i)
        if (bits & (1u << i))
            type = i;
    if (type == ctx.mem.memoryTypeCount) {
        vkDestroyImage(ctx.device, image, nullptr);
        throw std::runtime_error("no memory type can hold the shared image");
    }
    VkMemoryDedicatedAllocateInfo dedicated{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
    dedicated.image = image;
    VkImportMemoryWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR};
    import.pNext = &dedicated;
    import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT;
    import.handle = handle;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.pNext = &import;
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    VkResult r = vkAllocateMemory(ctx.device, &alloc, nullptr, &mem);
    if (r == VK_SUCCESS)
        r = vkBindImageMemory(ctx.device, image, mem, 0);
    if (r != VK_SUCCESS) {
        if (mem)
            vkFreeMemory(ctx.device, mem, nullptr);
        vkDestroyImage(ctx.device, image, nullptr);
        throw std::runtime_error("importing the shared image failed");
    }
    *outImage = image;
    *outMem = mem;
}

void settle_imported(nrvk::Context& ctx, VkImage imgs[3]) {
    ctx.one_shot([&](VkCommandBuffer cmd) {
        VkImageMemoryBarrier b[3]{};
        for (int i = 0; i < 3; ++i) {
            b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b[i].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b[i].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
            b[i].image = imgs[i];
            b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        }
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr,
            0, nullptr, 3, b);
    });
}

VkSemaphore import_timeline(VkDevice device, PFN_vkImportSemaphoreWin32HandleKHR importFn, HANDLE handle) {
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    ci.pNext = &type;
    VkSemaphore sem = VK_NULL_HANDLE;
    if (vkCreateSemaphore(device, &ci, nullptr, &sem) != VK_SUCCESS)
        throw std::runtime_error("could not create the bridge semaphore");
    VkImportSemaphoreWin32HandleInfoKHR import{VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR};
    import.semaphore = sem;
    import.handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT;
    import.handle = handle;
    if (importFn(device, &import) != VK_SUCCESS) {
        vkDestroySemaphore(device, sem, nullptr);
        throw std::runtime_error("importing the shared fence failed");
    }
    return sem;
}

void ownership(VkCommandBuffer cmd, VkImage imgs[3], uint32_t family, bool acquire) {
    VkImageMemoryBarrier b[3]{};
    for (int i = 0; i < 3; ++i) {
        b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b[i].oldLayout = b[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b[i].srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_EXTERNAL : family;
        b[i].dstQueueFamilyIndex = acquire ? family : VK_QUEUE_FAMILY_EXTERNAL;
        b[i].srcAccessMask = acquire ? 0u : VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b[i].dstAccessMask = acquire ? VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT : 0u;
        b[i].image = imgs[i];
        b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    vkCmdPipelineBarrier(cmd, acquire ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        acquire ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr,
        3, b);
}

nr::ColourFrame colour_frame(VkImage image, VkFormat format, VkImageUsageFlags usage, uint32_t w, uint32_t h) {
    nr::ColourFrame f;
    f.image = image;
    f.format = format;
    f.width = w;
    f.height = h;
    f.before = VK_IMAGE_LAYOUT_GENERAL;
    f.after = VK_IMAGE_LAYOUT_GENERAL;
    f.usage = usage;
    return f;
}

nr::EngineFrame engine_frame(VkImage colour, VkImage motion, VkImage depth, uint32_t w, uint32_t h,
    bool reset, int32_t depthInverted) {
    nr::EngineFrame ef;
    ef.colour = colour_frame(colour, kNetColourFormat, kNetUsage, w, h);
    ef.motion = colour_frame(motion, kMotionFormat, kNetUsage, w, h);
    ef.depth = colour_frame(depth, kDepthFormat, kNetUsage, w, h);
    ef.motion_scale_x = 1.0f;
    ef.motion_scale_y = 1.0f;
    ef.depth_inverted = depthInverted != 0;
    ef.reset = reset;
    ef.feature = 1;
    return ef;
}

nr::Controls engine_controls(float intensity) {
    nr::Controls c;
    c.intensity = intensity;
    c.reuse_every = 0;
    return c;
}

void warm_up(nrvk::Context& ctx, nr::Runtime* runtime, uint32_t w, uint32_t h) {
    // Private images: the game writes the shared ones concurrently.
    nrvk::Context::Image privColour = ctx.image(w, h, kNetColourFormat, true, true, true);
    nrvk::Context::Image privDepth = ctx.image(w, h, kDepthFormat, true, true, true);
    nrvk::Context::Image privMotion = ctx.image(w, h, kMotionFormat, true, true, true);
    try {
        nr::EngineFrame ef = engine_frame(privColour.handle, privMotion.handle, privDepth.handle, w, h, true, 0);
        ef.colour.before = ef.colour.after = privColour.layout;
        ef.motion.before = ef.motion.after = privMotion.layout;
        ef.depth.before = ef.depth.after = privDepth.layout;
        nr::Controls c = engine_controls(1.0f);
        ctx.one_shot([&](VkCommandBuffer cmd) { runtime->record_engine(cmd, ef, c); });
    } catch (...) {
        ctx.destroy(privColour);
        ctx.destroy(privDepth);
        ctx.destroy(privMotion);
        throw;
    }
    ctx.destroy(privColour);
    ctx.destroy(privDepth);
    ctx.destroy(privMotion);
}

void check_net_format(VkPhysicalDevice physical, VkFormat format, const char* name) {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    VkFormatFeatureFlags need = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((props.optimalTilingFeatures & need) != need)
        throw std::runtime_error(std::string("the GPU cannot sample/filter/store ") + name);
}

void mem_barrier(VkCommandBuffer cmd) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1,
        &b, 0, nullptr, 0, nullptr);
}

float edit_strength(uint32_t netW, uint32_t width) {
    if (netW < width && width)
        return 0.49f + 0.52f * float(netW) / float(width);
    return 1.0f;
}

VkSemaphore make_timeline(VkDevice device) {
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo ci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    ci.pNext = &type;
    VkSemaphore sem = VK_NULL_HANDLE;
    if (vkCreateSemaphore(device, &ci, nullptr, &sem) != VK_SUCCESS)
        throw std::runtime_error("could not create an internal timeline semaphore");
    return sem;
}

std::string latency_text(uint64_t sum, uint64_t count, char* buf, size_t len) {
    if (!count)
        return "-";
    std::snprintf(buf, len, "%.1f", double(sum) / double(count));
    return buf;
}

VkImageView make_view(VkDevice device, VkImage image, VkFormat format) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device, &vi, nullptr, &view) != VK_SUCCESS)
        throw std::runtime_error("could not create an async-pass image view");
    return view;
}

struct ApplyPush {
    uint32_t w, h;
    float invW, invH;
    float strength;
    float reject;
    float jitterDeltaU, jitterDeltaV;
    float motionScaleX, motionScaleY;
    float histJitterU, histJitterV;
    float keep;
    uint32_t hasHistory;
    uint32_t depthInverted;
};

struct CurPush {
    uint32_t netW, netH;
    float invNetW, invNetH;
};

float frame_reject(const AcuNrFrame* frame) {
    float r = 1.0f;
    if (frame->size >= offsetof(AcuNrFrame, reject) + sizeof(float))
        r = frame->reject;
    if (r < 0.0f)
        r = 0.0f;
    if (r > 4.0f)
        r = 4.0f;
    return r;
}

float frame_temporal(const AcuNrFrame* frame) {
    float temporal = 0.0f;
    if (frame->size >= offsetof(AcuNrFrame, temporal) + sizeof(float))
        temporal = frame->temporal;
    if (temporal < 0.0f)
        temporal = 0.0f;
    if (temporal > 0.9f)
        temporal = 0.9f;
    return temporal;
}

struct SnapPush {
    uint32_t netW, netH;
    float invNetW, invNetH;
    uint32_t renderW, renderH;
    uint32_t hasHistory;
};

struct AccPush {
    uint32_t netW, netH;
    float invNetW, invNetH;
    float motionScaleX, motionScaleY;
};

void build_apply_pipeline(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorSetLayoutBinding bindings[6]{};
    for (int i = 0; i < 6; ++i) {
        bindings[i].binding = uint32_t(i);
        bindings[i].descriptorType =
            i == 0 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 6;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &li, nullptr, &nr->applySetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass descriptor layout");
    VkDescriptorSetLayoutBinding histBindings[5]{};
    for (int i = 0; i < 5; ++i) {
        histBindings[i].binding = uint32_t(i);
        histBindings[i].descriptorType = (i == 1 || i == 3)
            ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
            : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        histBindings[i].descriptorCount = 1;
        histBindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo hli{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    hli.bindingCount = 5;
    hli.pBindings = histBindings;
    if (vkCreateDescriptorSetLayout(device, &hli, nullptr, &nr->histSetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply history descriptor layout");
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = sizeof(ApplyPush);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    VkDescriptorSetLayout setLayouts[2] = {nr->applySetLayout, nr->histSetLayout};
    pi.setLayoutCount = 2;
    pi.pSetLayouts = setLayouts;
    pi.pushConstantRangeCount = 1;
    pi.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &pi, nullptr, &nr->applyPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass pipeline layout");
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(kApplyDeltaSpv);
    mi.pCode = kApplyDeltaSpv;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &mi, nullptr, &module) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass shader module");
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = nr->applyPipelineLayout;
    VkResult pr = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &nr->applyPipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (pr != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass pipeline");
}

void build_snapshot_pipeline(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorSetLayoutBinding bindings[7]{};
    for (int i = 0; i < 7; ++i) {
        bindings[i].binding = uint32_t(i);
        bindings[i].descriptorType =
            i < 3 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 7;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &li, nullptr, &nr->snapSetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the snapshot descriptor layout");
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = sizeof(SnapPush);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1;
    pi.pSetLayouts = &nr->snapSetLayout;
    pi.pushConstantRangeCount = 1;
    pi.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &pi, nullptr, &nr->snapPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the snapshot pipeline layout");
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(kSnapshotSpv);
    mi.pCode = kSnapshotSpv;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &mi, nullptr, &module) != VK_SUCCESS)
        throw std::runtime_error("could not create the snapshot shader module");
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = nr->snapPipelineLayout;
    VkResult pr = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &nr->snapPipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (pr != VK_SUCCESS)
        throw std::runtime_error("could not create the snapshot pipeline");
}

void build_accumulate_pipeline(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorSetLayoutBinding bindings[3]{};
    for (int i = 0; i < 3; ++i) {
        bindings[i].binding = uint32_t(i);
        bindings[i].descriptorType =
            i < 2 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &li, nullptr, &nr->accSetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the accumulate descriptor layout");
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = sizeof(AccPush);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1;
    pi.pSetLayouts = &nr->accSetLayout;
    pi.pushConstantRangeCount = 1;
    pi.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &pi, nullptr, &nr->accPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the accumulate pipeline layout");
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(kAccumulateSpv);
    mi.pCode = kAccumulateSpv;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &mi, nullptr, &module) != VK_SUCCESS)
        throw std::runtime_error("could not create the accumulate shader module");
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = nr->accPipelineLayout;
    VkResult pr = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &nr->accPipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (pr != VK_SUCCESS)
        throw std::runtime_error("could not create the accumulate pipeline");
}

void build_current_pipeline(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorSetLayoutBinding bindings[2]{};
    for (int i = 0; i < 2; ++i) {
        bindings[i].binding = uint32_t(i);
        bindings[i].descriptorType =
            i == 0 ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &li, nullptr, &nr->currentSetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the current descriptor layout");
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = sizeof(CurPush);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1;
    pi.pSetLayouts = &nr->currentSetLayout;
    pi.pushConstantRangeCount = 1;
    pi.pPushConstantRanges = &push;
    if (vkCreatePipelineLayout(device, &pi, nullptr, &nr->currentPipelineLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the current pipeline layout");
    VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    mi.codeSize = sizeof(kCurrentSpv);
    mi.pCode = kCurrentSpv;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device, &mi, nullptr, &module) != VK_SUCCESS)
        throw std::runtime_error("could not create the current shader module");
    VkPipelineShaderStageCreateInfo stage{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    stage.module = module;
    stage.pName = "main";
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = stage;
    ci.layout = nr->currentPipelineLayout;
    VkResult pr = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &nr->currentPipeline);
    vkDestroyShaderModule(device, module, nullptr);
    if (pr != VK_SUCCESS)
        throw std::runtime_error("could not create the current pipeline");
}

void write_current_set(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorImageInfo colour{};
    colour.sampler = nr->linearSampler;
    colour.imageView = nr->colourView;
    colour.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo cur{};
    cur.imageView = nr->cur.view;
    cur.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[2]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = nr->currentSet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &colour;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = nr->currentSet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[1].pImageInfo = &cur;
    vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
}

void write_apply_set(AcuNr* nr, int s, int q) {
    VkDevice device = nr->ctx.device;
    VkDescriptorImageInfo colour{};
    colour.imageView = nr->colourView;
    colour.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo netOut{};
    netOut.sampler = nr->linearSampler;
    netOut.imageView = nr->out[s].view;
    netOut.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo netIn{};
    netIn.sampler = nr->linearSampler;
    netIn.imageView = nr->in[s].view;
    netIn.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo acc{};
    acc.sampler = nr->linearSampler;
    acc.imageView = nr->acc[s][q].view;
    acc.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo cur{};
    cur.sampler = nr->linearSampler;
    cur.imageView = nr->cur.view;
    cur.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo curDepth{};
    curDepth.sampler = nr->linearSampler;
    curDepth.imageView = nr->depthView;
    curDepth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[6]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = nr->applySet[s][q];
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[0].pImageInfo = &colour;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = nr->applySet[s][q];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &netOut;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = nr->applySet[s][q];
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[2].pImageInfo = &netIn;
    writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[3].dstSet = nr->applySet[s][q];
    writes[3].dstBinding = 3;
    writes[3].descriptorCount = 1;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[3].pImageInfo = &acc;
    writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[4].dstSet = nr->applySet[s][q];
    writes[4].dstBinding = 4;
    writes[4].descriptorCount = 1;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[4].pImageInfo = &cur;
    writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[5].dstSet = nr->applySet[s][q];
    writes[5].dstBinding = 5;
    writes[5].descriptorCount = 1;
    writes[5].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[5].pImageInfo = &curDepth;
    vkUpdateDescriptorSets(device, 6, writes, 0, nullptr);
}

void write_acc_set(AcuNr* nr, int s, int q) {
    VkDevice device = nr->ctx.device;
    VkDescriptorImageInfo prev{};
    prev.sampler = nr->linearSampler;
    prev.imageView = nr->acc[s][q].view;
    prev.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo motion{};
    motion.sampler = nr->linearSampler;
    motion.imageView = nr->motionView;
    motion.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo next{};
    next.imageView = nr->acc[s][1 - q].view;
    next.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[3]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = nr->accSet[s][q];
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &prev;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = nr->accSet[s][q];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &motion;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = nr->accSet[s][q];
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[2].pImageInfo = &next;
    vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
}

void write_snap_set(AcuNr* nr, int p, int q) {
    VkDevice device = nr->ctx.device;
    VkDescriptorImageInfo colour{};
    colour.sampler = nr->linearSampler;
    colour.imageView = nr->colourView;
    colour.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo depth{};
    depth.sampler = nr->linearSampler;
    depth.imageView = nr->depthView;
    depth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo history{};
    history.sampler = nr->linearSampler;
    history.imageView = nr->acc[1 - p][q].view;
    history.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo out{};
    out.imageView = nr->out[p].view;
    out.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo in{};
    in.imageView = nr->in[p].view;
    in.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo snapDepth{};
    snapDepth.imageView = nr->snapDepth.view;
    snapDepth.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo snapMotion{};
    snapMotion.imageView = nr->snapMotion.view;
    snapMotion.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[7]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = nr->snapSet[p][q];
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[0].pImageInfo = &colour;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = nr->snapSet[p][q];
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &depth;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = nr->snapSet[p][q];
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[2].pImageInfo = &history;
    writes[3].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[3].dstSet = nr->snapSet[p][q];
    writes[3].dstBinding = 3;
    writes[3].descriptorCount = 1;
    writes[3].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[3].pImageInfo = &out;
    writes[4].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[4].dstSet = nr->snapSet[p][q];
    writes[4].dstBinding = 4;
    writes[4].descriptorCount = 1;
    writes[4].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[4].pImageInfo = &in;
    writes[5].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[5].dstSet = nr->snapSet[p][q];
    writes[5].dstBinding = 5;
    writes[5].descriptorCount = 1;
    writes[5].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[5].pImageInfo = &snapDepth;
    writes[6].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[6].dstSet = nr->snapSet[p][q];
    writes[6].dstBinding = 6;
    writes[6].descriptorCount = 1;
    writes[6].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[6].pImageInfo = &snapMotion;
    vkUpdateDescriptorSets(device, 7, writes, 0, nullptr);
}

void write_hist_set(AcuNr* nr, int i) {
    VkDevice device = nr->ctx.device;
    VkDescriptorImageInfo editPrev{};
    editPrev.sampler = nr->linearSampler;
    editPrev.imageView = nr->editHist[i].view;
    editPrev.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo editNext{};
    editNext.imageView = nr->editHist[1 - i].view;
    editNext.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo prevColour{};
    prevColour.sampler = nr->linearSampler;
    prevColour.imageView = nr->prevColour[i].view;
    prevColour.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo prevColourNext{};
    prevColourNext.imageView = nr->prevColour[1 - i].view;
    prevColourNext.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo motion{};
    motion.sampler = nr->linearSampler;
    motion.imageView = nr->motionView;
    motion.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[5]{};
    VkDescriptorImageInfo* infos[5] = {&editPrev, &editNext, &prevColour, &prevColourNext, &motion};
    for (int binding = 0; binding < 5; ++binding) {
        writes[binding].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[binding].dstSet = nr->histSet[i];
        writes[binding].dstBinding = uint32_t(binding);
        writes[binding].descriptorCount = 1;
        writes[binding].descriptorType = (binding == 1 || binding == 3)
            ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE
            : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[binding].pImageInfo = infos[binding];
    }
    vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
}

void build_desc_sets(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    VkDescriptorPoolSize sizes[2]{};
    sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    sizes[0].descriptorCount = 48;
    sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sizes[1].descriptorCount = 64;
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 24;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(device, &dpi, nullptr, &nr->descPool) != VK_SUCCESS)
        throw std::runtime_error("could not create the async descriptor pool");
    VkDescriptorSetLayout applyLayouts[4] = {
        nr->applySetLayout, nr->applySetLayout, nr->applySetLayout, nr->applySetLayout};
    VkDescriptorSet applySets[4]{};
    VkDescriptorSetAllocateInfo applyAi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    applyAi.descriptorPool = nr->descPool;
    applyAi.descriptorSetCount = 4;
    applyAi.pSetLayouts = applyLayouts;
    if (vkAllocateDescriptorSets(device, &applyAi, applySets) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the apply descriptor sets");
    nr->applySet[0][0] = applySets[0];
    nr->applySet[0][1] = applySets[1];
    nr->applySet[1][0] = applySets[2];
    nr->applySet[1][1] = applySets[3];
    VkDescriptorSetLayout accLayouts[4] = {
        nr->accSetLayout, nr->accSetLayout, nr->accSetLayout, nr->accSetLayout};
    VkDescriptorSet accSets[4]{};
    VkDescriptorSetAllocateInfo accAi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    accAi.descriptorPool = nr->descPool;
    accAi.descriptorSetCount = 4;
    accAi.pSetLayouts = accLayouts;
    if (vkAllocateDescriptorSets(device, &accAi, accSets) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the accumulate descriptor sets");
    nr->accSet[0][0] = accSets[0];
    nr->accSet[0][1] = accSets[1];
    nr->accSet[1][0] = accSets[2];
    nr->accSet[1][1] = accSets[3];
    VkDescriptorSetLayout snapLayouts[4] = {
        nr->snapSetLayout, nr->snapSetLayout, nr->snapSetLayout, nr->snapSetLayout};
    VkDescriptorSet snapSets[4]{};
    VkDescriptorSetAllocateInfo snapAi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    snapAi.descriptorPool = nr->descPool;
    snapAi.descriptorSetCount = 4;
    snapAi.pSetLayouts = snapLayouts;
    if (vkAllocateDescriptorSets(device, &snapAi, snapSets) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the snapshot descriptor sets");
    nr->snapSet[0][0] = snapSets[0];
    nr->snapSet[0][1] = snapSets[1];
    nr->snapSet[1][0] = snapSets[2];
    nr->snapSet[1][1] = snapSets[3];
    VkDescriptorSetAllocateInfo currentAi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    currentAi.descriptorPool = nr->descPool;
    currentAi.descriptorSetCount = 1;
    currentAi.pSetLayouts = &nr->currentSetLayout;
    if (vkAllocateDescriptorSets(device, &currentAi, &nr->currentSet) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the current descriptor set");
    VkDescriptorSetLayout histLayouts[2] = {nr->histSetLayout, nr->histSetLayout};
    VkDescriptorSetAllocateInfo histAi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    histAi.descriptorPool = nr->descPool;
    histAi.descriptorSetCount = 2;
    histAi.pSetLayouts = histLayouts;
    if (vkAllocateDescriptorSets(device, &histAi, nr->histSet) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the apply history descriptor sets");
    write_current_set(nr);
    write_hist_set(nr, 0);
    write_hist_set(nr, 1);
    for (int s = 0; s < 2; ++s)
        for (int q = 0; q < 2; ++q)
            write_apply_set(nr, s, q);
    for (int s = 0; s < 2; ++s)
        for (int q = 0; q < 2; ++q)
            write_acc_set(nr, s, q);
    for (int p = 0; p < 2; ++p)
        for (int q = 0; q < 2; ++q)
            write_snap_set(nr, p, q);
}

void build_async(AcuNr* nr) {
    check_net_format(nr->ctx.physical, kNetColourFormat, "VK_FORMAT_R32G32B32A32_SFLOAT");
    check_net_format(nr->ctx.physical, kEditFormat, "VK_FORMAT_R16G16B16A16_SFLOAT");
    check_net_format(nr->ctx.physical, kColourFormat, "VK_FORMAT_R8G8B8A8_UNORM");
    for (int i = 0; i < 2; ++i) {
        nr->editHist[i] = nr->ctx.image(nr->width, nr->height, kEditFormat, true, false, true);
        nr->ctx.transition(nr->editHist[i], VK_IMAGE_LAYOUT_GENERAL);
        nr->prevColour[i] = nr->ctx.image(nr->width, nr->height, kColourFormat, true, false, true);
        nr->ctx.transition(nr->prevColour[i], VK_IMAGE_LAYOUT_GENERAL);
    }
    for (int s = 0; s < 2; ++s) {
        nr->out[s] = nr->ctx.image(nr->netW, nr->netH, kNetColourFormat, true, false, true);
        nr->ctx.transition(nr->out[s], VK_IMAGE_LAYOUT_GENERAL);
        nr->in[s] = nr->ctx.image(nr->netW, nr->netH, kNetColourFormat, true, false, true);
        nr->ctx.transition(nr->in[s], VK_IMAGE_LAYOUT_GENERAL);
        for (int q = 0; q < 2; ++q) {
            nr->acc[s][q] = nr->ctx.image(nr->netW, nr->netH, kAccFormat, true, false, true);
            nr->ctx.transition(nr->acc[s][q], VK_IMAGE_LAYOUT_GENERAL);
        }
    }
    nr->snapDepth = nr->ctx.image(nr->netW, nr->netH, kDepthFormat, true, false, true);
    nr->ctx.transition(nr->snapDepth, VK_IMAGE_LAYOUT_GENERAL);
    nr->snapMotion = nr->ctx.image(nr->netW, nr->netH, kMotionFormat, true, false, true);
    nr->ctx.transition(nr->snapMotion, VK_IMAGE_LAYOUT_GENERAL);
    nr->cur = nr->ctx.image(nr->netW, nr->netH, kNetColourFormat, true, false, true);
    nr->ctx.transition(nr->cur, VK_IMAGE_LAYOUT_GENERAL);
    VkDevice device = nr->ctx.device;
    nr->colourView = make_view(device, nr->colourImage, kColourFormat);
    nr->depthView = make_view(device, nr->depthImage, kDepthFormat);
    nr->motionView = make_view(device, nr->motionImage, kMotionFormat);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.unnormalizedCoordinates = VK_FALSE;
    if (vkCreateSampler(device, &si, nullptr, &nr->linearSampler) != VK_SUCCESS)
        throw std::runtime_error("could not create the async sampler");
    build_apply_pipeline(nr);
    build_snapshot_pipeline(nr);
    build_accumulate_pipeline(nr);
    build_current_pipeline(nr);
    build_desc_sets(nr);
}

void record_accumulate(AcuNr* nr, VkCommandBuffer cmd, int s, const AcuNrFrame* frame) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->accPipeline);
    VkDescriptorSet set = nr->accSet[s][nr->pp[s]];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->accPipelineLayout, 0, 1, &set, 0, nullptr);
    AccPush push{nr->netW, nr->netH, 1.0f / float(nr->netW), 1.0f / float(nr->netH), frame->motionScaleX,
        frame->motionScaleY};
    vkCmdPushConstants(cmd, nr->accPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (nr->netW + 7) / 8, (nr->netH + 7) / 8, 1);
}

void record_snapshot(AcuNr* nr, VkCommandBuffer cmd, int p, uint32_t hasHistory) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->snapPipeline);
    VkDescriptorSet set = nr->snapSet[p][nr->pp[1 - p]];
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->snapPipelineLayout, 0, 1, &set, 0, nullptr);
    SnapPush push{nr->netW, nr->netH, 1.0f / float(nr->netW), 1.0f / float(nr->netH), nr->width, nr->height,
        hasHistory};
    vkCmdPushConstants(cmd, nr->snapPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (nr->netW + 7) / 8, (nr->netH + 7) / 8, 1);
}

void clear_slot_motion(AcuNr* nr, VkCommandBuffer cmd, int p) {
    VkClearColorValue zero{};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, nr->acc[p][nr->pp[p]].handle, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &range);
}

void record_apply(AcuNr* nr, VkCommandBuffer cmd, const AcuNrFrame* frame) {
    int s = nr->applied;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->applyPipeline);
    VkDescriptorSet set = nr->applySet[s][nr->pp[s]];
    VkDescriptorSet sets[2] = {set, nr->histSet[nr->histIdx]};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->applyPipelineLayout, 0, 2, sets, 0, nullptr);
    float keep = frame_temporal(frame);
    ApplyPush push{nr->width, nr->height, 1.0f / float(nr->width), 1.0f / float(nr->height),
        edit_strength(nr->netW, nr->width), frame_reject(frame), (nr->slotJitterX[s] - frame->jitterX) / float(nr->width),
        (nr->slotJitterY[s] - frame->jitterY) / float(nr->height), frame->motionScaleX, frame->motionScaleY,
        (nr->prevJitterX - frame->jitterX) / float(nr->width),
        (nr->prevJitterY - frame->jitterY) / float(nr->height), keep,
        nr->histValid ? 1u : 0u, frame->depthInverted != 0 ? 1u : 0u};
    vkCmdPushConstants(cmd, nr->applyPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (nr->width + 7) / 8, (nr->height + 7) / 8, 1);
}

void record_current(AcuNr* nr, VkCommandBuffer cmd) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->currentPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->currentPipelineLayout, 0, 1, &nr->currentSet, 0,
        nullptr);
    CurPush push{nr->netW, nr->netH, 1.0f / float(nr->netW), 1.0f / float(nr->netH)};
    vkCmdPushConstants(cmd, nr->currentPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (nr->netW + 7) / 8, (nr->netH + 7) / 8, 1);
}

void record_job_engine(AcuNr* nr, VkCommandBuffer cmd, int p, bool hasHistory, const AcuNrFrame* frame) {
    nr::EngineFrame ef = engine_frame(nr->out[p].handle, nr->snapMotion.handle, nr->snapDepth.handle, nr->netW,
        nr->netH, nr->needReset || !hasHistory, frame->depthInverted);
    nr::Controls c = engine_controls(frame->intensity);
    nr->runtime->record_engine(cmd, ef, c);
}

bool create_bridge_textures(ID3D12Device* device, uint32_t w, uint32_t h, AcuNr* nr) {
    struct Spec {
        DXGI_FORMAT format;
        D3D12_RESOURCE_FLAGS flags;
        ID3D12Resource** outRes;
        HANDLE* outHandle;
    };
    Spec specs[3] = {
        {DXGI_FORMAT_R8G8B8A8_UNORM, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, &nr->bridgeColour,
            &nr->colourHandle},
        {DXGI_FORMAT_R32_FLOAT, D3D12_RESOURCE_FLAG_NONE, &nr->bridgeDepth, &nr->depthHandle},
        {DXGI_FORMAT_R16G16_FLOAT, D3D12_RESOURCE_FLAG_NONE, &nr->bridgeMotion, &nr->motionHandle},
    };
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = D3D12_HEAP_TYPE_DEFAULT;
    for (const Spec& s : specs) {
        D3D12_RESOURCE_DESC desc{};
        desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        desc.Width = w;
        desc.Height = h;
        desc.DepthOrArraySize = 1;
        desc.MipLevels = 1;
        desc.Format = s.format;
        desc.SampleDesc.Count = 1;
        desc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
        desc.Flags = s.flags;
        ID3D12Resource* res = nullptr;
        if (FAILED(device->CreateCommittedResource(
                &heap, D3D12_HEAP_FLAG_SHARED, &desc, D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&res))) ||
            !res)
            return false;
        HANDLE shared = nullptr;
        if (FAILED(device->CreateSharedHandle(res, nullptr, GENERIC_ALL, nullptr, &shared)) || !shared) {
            res->Release();
            return false;
        }
        *s.outRes = res;
        *s.outHandle = shared;
    }
    return true;
}

void set_copy_barrier(D3D12_RESOURCE_BARRIER* b, ID3D12Resource* res, D3D12_RESOURCE_STATES before,
    D3D12_RESOURCE_STATES after) {
    b->Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b->Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    b->Transition.pResource = res;
    b->Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b->Transition.StateBefore = before;
    b->Transition.StateAfter = after;
}

void record_copy_in(AcuNr* nr) {
    D3D12_RESOURCE_BARRIER toCopy[6]{};
    set_copy_barrier(&toCopy[0], nr->callerColour, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    set_copy_barrier(&toCopy[1], nr->callerDepth, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    set_copy_barrier(&toCopy[2], nr->callerMotion, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    set_copy_barrier(&toCopy[3], nr->bridgeColour, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    set_copy_barrier(&toCopy[4], nr->bridgeDepth, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    set_copy_barrier(&toCopy[5], nr->bridgeMotion, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    nr->copyIn->ResourceBarrier(6, toCopy);
    nr->copyIn->CopyResource(nr->bridgeColour, nr->callerColour);
    nr->copyIn->CopyResource(nr->bridgeDepth, nr->callerDepth);
    nr->copyIn->CopyResource(nr->bridgeMotion, nr->callerMotion);
    D3D12_RESOURCE_BARRIER toCommon[6]{};
    set_copy_barrier(&toCommon[0], nr->callerColour, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[1], nr->callerDepth, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[2], nr->callerMotion, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[3], nr->bridgeColour, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[4], nr->bridgeDepth, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[5], nr->bridgeMotion, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    nr->copyIn->ResourceBarrier(6, toCommon);
}

void record_copy_out(AcuNr* nr) {
    D3D12_RESOURCE_BARRIER toCopy[2]{};
    set_copy_barrier(&toCopy[0], nr->callerColour, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    set_copy_barrier(&toCopy[1], nr->bridgeColour, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    nr->copyOut->ResourceBarrier(2, toCopy);
    nr->copyOut->CopyResource(nr->callerColour, nr->bridgeColour);
    D3D12_RESOURCE_BARRIER toCommon[2]{};
    set_copy_barrier(&toCommon[0], nr->callerColour, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
    set_copy_barrier(&toCommon[1], nr->bridgeColour, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    nr->copyOut->ResourceBarrier(2, toCommon);
}

bool wait_slot_copies(AcuNr* nr, uint64_t slot) {
    uint64_t value = nr->copyValues[slot];
    if (!value || nr->fence->GetCompletedValue() >= value)
        return true;
    HANDLE event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event)
        return false;
    bool ok = false;
    if (SUCCEEDED(nr->fence->SetEventOnCompletion(value, event)))
        ok = WaitForSingleObject(event, 2000) == WAIT_OBJECT_0 &&
            nr->fence->GetCompletedValue() >= value;
    CloseHandle(event);
    return ok;
}

void build_ring(AcuNr* nr) {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = nr->ctx.family;
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    if (vkCreateCommandPool(nr->ctx.device, &pi, nullptr, &nr->pool) != VK_SUCCESS)
        throw std::runtime_error("could not create the command pool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = nr->pool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 3;
    if (vkAllocateCommandBuffers(nr->ctx.device, &ai, nr->cmds) != VK_SUCCESS)
        throw std::runtime_error("could not allocate command buffers");
    VkCommandBufferAllocateInfo ji{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ji.commandPool = nr->pool;
    ji.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ji.commandBufferCount = 2;
    if (vkAllocateCommandBuffers(nr->ctx.device, &ji, nr->jobCmds) != VK_SUCCESS)
        throw std::runtime_error("could not allocate job command buffers");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; // the first wait of each slot must pass without a prior submit
    for (int i = 0; i < 3; ++i)
        if (vkCreateFence(nr->ctx.device, &fi, nullptr, &nr->fences[i]) != VK_SUCCESS)
            throw std::runtime_error("could not create ring fences");
    for (int i = 0; i < 2; ++i)
        if (vkCreateFence(nr->ctx.device, &fi, nullptr, &nr->jobFences[i]) != VK_SUCCESS)
            throw std::runtime_error("could not create job fences");
    nr->q0Timeline = make_timeline(nr->ctx.device);
    nr->jobTimeline = make_timeline(nr->ctx.device);
}

VkDeviceSize round256(VkDeviceSize n) {
    return (n + 255) & ~VkDeviceSize(255);
}

void relay_layout(AcuNr* nr) {
    nr->upColourBytes = VkDeviceSize(nr->netW) * nr->netH * 16;
    nr->upMotionBytes = VkDeviceSize(nr->netW) * nr->netH * 4;
    nr->upDepthBytes = nr->upMotionBytes;
    nr->upMotionOff = round256(nr->upColourBytes);
    nr->upDepthOff = round256(nr->upMotionOff + nr->upMotionBytes);
    nr->downColourBytes = nr->upColourBytes;
}

AcuNr::StageBuf make_stage(nrvk::Context& ctx, VkDeviceSize bytes, bool preferCached) {
    AcuNr::StageBuf s;
    s.bytes = bytes;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = bytes;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (vkCreateBuffer(ctx.device, &bi, nullptr, &s.handle) != VK_SUCCESS)
        throw std::runtime_error("could not create a relay staging buffer");
    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(ctx.device, s.handle, &req);
    const VkMemoryPropertyFlags want =
        preferCached ? VK_MEMORY_PROPERTY_HOST_CACHED_BIT : VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = ctx.mem.memoryTypeCount;
    for (uint32_t i = 0; i < ctx.mem.memoryTypeCount && type == ctx.mem.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (ctx.mem.memoryTypes[i].propertyFlags &
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | want)) ==
                (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | want))
            type = i;
    for (uint32_t i = 0; i < ctx.mem.memoryTypeCount && type == ctx.mem.memoryTypeCount; ++i)
        if ((req.memoryTypeBits & (1u << i)) &&
            (ctx.mem.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
            type = i;
    if (type == ctx.mem.memoryTypeCount) {
        vkDestroyBuffer(ctx.device, s.handle, nullptr);
        throw std::runtime_error("no host-visible memory type for a relay staging buffer");
    }
    s.coherent = (ctx.mem.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) != 0;
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = type;
    if (vkAllocateMemory(ctx.device, &alloc, nullptr, &s.memory) != VK_SUCCESS) {
        vkDestroyBuffer(ctx.device, s.handle, nullptr);
        throw std::runtime_error("could not allocate a relay staging buffer");
    }
    if (vkBindBufferMemory(ctx.device, s.handle, s.memory, 0) != VK_SUCCESS ||
        vkMapMemory(ctx.device, s.memory, 0, bytes, 0, &s.mapped) != VK_SUCCESS) {
        vkFreeMemory(ctx.device, s.memory, nullptr);
        vkDestroyBuffer(ctx.device, s.handle, nullptr);
        throw std::runtime_error("could not map a relay staging buffer");
    }
    std::memset(s.mapped, 0, size_t(bytes));
    return s;
}

void destroy_stage(VkDevice device, AcuNr::StageBuf& s) {
    if (!device)
        return;
    if (s.mapped)
        vkUnmapMemory(device, s.memory);
    if (s.handle)
        vkDestroyBuffer(device, s.handle, nullptr);
    if (s.memory)
        vkFreeMemory(device, s.memory, nullptr);
    s = AcuNr::StageBuf{};
}

void invalidate_stage(VkDevice device, AcuNr::StageBuf& s) {
    if (s.coherent || !s.mapped)
        return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    r.memory = s.memory;
    // bytes is not a multiple of nonCoherentAtomSize, so only WHOLE_SIZE is a valid range here.
    r.size = VK_WHOLE_SIZE;
    vkInvalidateMappedMemoryRanges(device, 1, &r);
}

void flush_stage(VkDevice device, AcuNr::StageBuf& s) {
    if (s.coherent || !s.mapped)
        return;
    VkMappedMemoryRange r{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE};
    r.memory = s.memory;
    // bytes is not a multiple of nonCoherentAtomSize, so only WHOLE_SIZE is a valid range here.
    r.size = VK_WHOLE_SIZE;
    vkFlushMappedMemoryRanges(device, 1, &r);
}

void barrier_host_read(VkCommandBuffer cmd) {
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &b, 0,
        nullptr, 0, nullptr);
}

VkResult submit_locked(AcuNr* nr, VkQueue queue, const VkSubmitInfo* si, VkFence fence) {
    std::lock_guard<std::mutex> lk(nr->submitMutex);
    return vkQueueSubmit(queue, 1, si, fence);
}

void copy_image_to_up(AcuNr* nr, VkCommandBuffer cmd, int p) {
    VkBufferImageCopy regions[3]{};
    for (int i = 0; i < 3; ++i) {
        regions[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions[i].imageExtent = {nr->netW, nr->netH, 1};
    }
    regions[0].bufferOffset = 0;
    regions[1].bufferOffset = nr->upMotionOff;
    regions[2].bufferOffset = nr->upDepthOff;
    vkCmdCopyImageToBuffer(cmd, nr->out[p].handle, VK_IMAGE_LAYOUT_GENERAL, nr->upA.handle, 1, &regions[0]);
    vkCmdCopyImageToBuffer(cmd, nr->snapMotion.handle, VK_IMAGE_LAYOUT_GENERAL, nr->upA.handle, 1, &regions[1]);
    vkCmdCopyImageToBuffer(cmd, nr->snapDepth.handle, VK_IMAGE_LAYOUT_GENERAL, nr->upA.handle, 1, &regions[2]);
}

void record_relay_net(AcuNr* nr, VkCommandBuffer cmd, const AcuNr::RelayJob& job) {
    mem_barrier(cmd);
    VkBufferImageCopy regions[3]{};
    for (int i = 0; i < 3; ++i) {
        regions[i].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        regions[i].imageExtent = {nr->netW, nr->netH, 1};
    }
    regions[0].bufferOffset = 0;
    regions[1].bufferOffset = nr->upMotionOff;
    regions[2].bufferOffset = nr->upDepthOff;
    vkCmdCopyBufferToImage(cmd, nr->upB.handle, nr->netColour.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &regions[0]);
    vkCmdCopyBufferToImage(cmd, nr->upB.handle, nr->netMotion.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &regions[1]);
    vkCmdCopyBufferToImage(cmd, nr->upB.handle, nr->netDepth.handle, VK_IMAGE_LAYOUT_GENERAL, 1, &regions[2]);
    mem_barrier(cmd);
    nr::EngineFrame ef = engine_frame(nr->netColour.handle, nr->netMotion.handle, nr->netDepth.handle, nr->netW,
        nr->netH, job.reset, job.depthInverted);
    nr::Controls c = engine_controls(job.intensity);
    nr->runtime->record_engine(cmd, ef, c);
    mem_barrier(cmd);
    VkBufferImageCopy down{};
    down.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    down.imageExtent = {nr->netW, nr->netH, 1};
    vkCmdCopyImageToBuffer(cmd, nr->netColour.handle, VK_IMAGE_LAYOUT_GENERAL, nr->downB.handle, 1, &down);
    barrier_host_read(cmd);
}

void record_relay_ctx(AcuNr* nr, VkCommandBuffer cmd, int slot) {
    mem_barrier(cmd);
    VkBufferImageCopy down{};
    down.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    down.imageExtent = {nr->netW, nr->netH, 1};
    vkCmdCopyBufferToImage(cmd, nr->downA.handle, nr->out[slot].handle, VK_IMAGE_LAYOUT_GENERAL, 1, &down);
    mem_barrier(cmd);
}

void relay_fail(AcuNr* nr, const AcuNr::RelayJob& job, const std::string& what) {
    {
        std::lock_guard<std::mutex> lk(nr->relayMutex);
        nr->relayError = what;
        nr->relayFailed.store(true);
    }
    VkSemaphoreSignalInfo sig{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
    sig.semaphore = nr->jobTimeline;
    sig.value = job.jobSig;
    vkSignalSemaphore(nr->ctx.device, &sig);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    std::lock_guard<std::mutex> lk(nr->submitMutex);
    vkQueueSubmit(nr->ctx.queue2, 1, &si, nr->jobFences[job.fence]);
}

bool relay_begin(AcuNr* nr, VkCommandBuffer cmd) {
    if (vkResetCommandBuffer(cmd, 0) != VK_SUCCESS)
        return false;
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    return vkBeginCommandBuffer(cmd, &bi) == VK_SUCCESS;
}

void relay_main(AcuNr* nr) {
    for (;;) {
        AcuNr::RelayJob job{};
        {
            std::unique_lock<std::mutex> lk(nr->relayMutex);
            nr->relayCv.wait(lk, [&] { return nr->relayStop || nr->relayPending; });
            if (nr->relayStop)
                return;
            job = nr->relayJob;
            nr->relayPending = false;
        }
        const auto wall0 = std::chrono::steady_clock::now();
        VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
        wi.semaphoreCount = 1;
        wi.pSemaphores = &nr->q0Timeline;
        wi.pValues = &job.q0Sig;
        if (vkWaitSemaphores(nr->ctx.device, &wi, 2000000000ull) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: the game-GPU upload never completed");
            continue;
        }
        invalidate_stage(nr->ctx.device, nr->upA);
        std::memcpy(nr->upB.mapped, nr->upA.mapped, size_t(nr->upB.bytes));
        flush_stage(nr->netCtx.device, nr->upB);
        if (!relay_begin(nr, nr->relayNetCmd)) {
            relay_fail(nr, job, "relay: could not begin the network command buffer");
            continue;
        }
        try {
            record_relay_net(nr, nr->relayNetCmd, job);
        } catch (const std::exception& e) {
            relay_fail(nr, job, e.what());
            continue;
        } catch (...) {
            relay_fail(nr, job, "relay: network record failed");
            continue;
        }
        if (vkEndCommandBuffer(nr->relayNetCmd) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: could not close the network command buffer");
            continue;
        }
        vkResetFences(nr->netCtx.device, 1, &nr->relayNetFence);
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1;
        si.pCommandBuffers = &nr->relayNetCmd;
        if (vkQueueSubmit(nr->netCtx.queue, 1, &si, nr->relayNetFence) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: network submit failed");
            continue;
        }
        if (vkWaitForFences(nr->netCtx.device, 1, &nr->relayNetFence, VK_TRUE, 2000000000ull) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: the network job never completed");
            continue;
        }
        nr->netMs.store(nr->runtime->average_gpu_ms());
        invalidate_stage(nr->netCtx.device, nr->downB);
        std::memcpy(nr->downA.mapped, nr->downB.mapped, size_t(nr->downColourBytes));
        flush_stage(nr->ctx.device, nr->downA);
        if (!relay_begin(nr, nr->relayCtxCmd)) {
            relay_fail(nr, job, "relay: could not begin the result command buffer");
            continue;
        }
        record_relay_ctx(nr, nr->relayCtxCmd, job.slot);
        if (vkEndCommandBuffer(nr->relayCtxCmd) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: could not close the result command buffer");
            continue;
        }
        VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
        ts.signalSemaphoreValueCount = 1;
        ts.pSignalSemaphoreValues = &job.jobSig;
        VkSubmitInfo ci{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        ci.pNext = &ts;
        ci.signalSemaphoreCount = 1;
        ci.pSignalSemaphores = &nr->jobTimeline;
        ci.commandBufferCount = 1;
        ci.pCommandBuffers = &nr->relayCtxCmd;
        if (submit_locked(nr, nr->ctx.queue2, &ci, nr->jobFences[job.fence]) != VK_SUCCESS) {
            relay_fail(nr, job, "relay: result submit failed");
            continue;
        }
        const auto wall1 = std::chrono::steady_clock::now();
        nr->relayWallUs +=
            uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(wall1 - wall0).count());
        ++nr->relayWallCount;
    }
}

std::string dxgi_adapter_name(const LUID& luid) {
    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory))))
        return {};
    std::string name;
    IDXGIAdapter1* adapter = nullptr;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.AdapterLuid.LowPart == luid.LowPart && d.AdapterLuid.HighPart == luid.HighPart)
            name = to_utf8(d.Description);
        adapter->Release();
    }
    factory->Release();
    return name;
}

void build_relay(AcuNr* nr) {
    relay_layout(nr);
    nr->netColour = nr->netCtx.image(nr->netW, nr->netH, kNetColourFormat, true, false, true);
    nr->netCtx.transition(nr->netColour, VK_IMAGE_LAYOUT_GENERAL);
    nr->netMotion = nr->netCtx.image(nr->netW, nr->netH, kMotionFormat, true, false, true);
    nr->netCtx.transition(nr->netMotion, VK_IMAGE_LAYOUT_GENERAL);
    nr->netDepth = nr->netCtx.image(nr->netW, nr->netH, kDepthFormat, true, false, true);
    nr->netCtx.transition(nr->netDepth, VK_IMAGE_LAYOUT_GENERAL);
    const VkDeviceSize upBytes = nr->upDepthOff + nr->upDepthBytes;
    nr->upA = make_stage(nr->ctx, upBytes, true);
    nr->upB = make_stage(nr->netCtx, upBytes, false);
    nr->downB = make_stage(nr->netCtx, nr->downColourBytes, true);
    nr->downA = make_stage(nr->ctx, nr->downColourBytes, false);
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = nr->netCtx.family;
    if (vkCreateCommandPool(nr->netCtx.device, &pi, nullptr, &nr->relayNetPool) != VK_SUCCESS)
        throw std::runtime_error("could not create the relay network pool");
    pi.queueFamilyIndex = nr->ctx.family;
    if (vkCreateCommandPool(nr->ctx.device, &pi, nullptr, &nr->relayCtxPool) != VK_SUCCESS)
        throw std::runtime_error("could not create the relay result pool");
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    ai.commandPool = nr->relayNetPool;
    if (vkAllocateCommandBuffers(nr->netCtx.device, &ai, &nr->relayNetCmd) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the relay network command buffer");
    ai.commandPool = nr->relayCtxPool;
    if (vkAllocateCommandBuffers(nr->ctx.device, &ai, &nr->relayCtxCmd) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the relay result command buffer");
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    if (vkCreateFence(nr->netCtx.device, &fi, nullptr, &nr->relayNetFence) != VK_SUCCESS)
        throw std::runtime_error("could not create the relay network fence");
    nr->relayStop = false;
    nr->relayPending = false;
    nr->relayThread = std::thread(relay_main, nr);
}

void release_gpu(AcuNr* nr) {
    if (nr->relayThread.joinable()) {
        {
            std::lock_guard<std::mutex> lk(nr->relayMutex);
            nr->relayStop = true;
        }
        nr->relayCv.notify_all();
        nr->relayThread.join();
    }
    if (nr->ctx.device)
        vkDeviceWaitIdle(nr->ctx.device);
    if (nr->netCtx.device)
        vkDeviceWaitIdle(nr->netCtx.device);
    nr->runtime.reset();
    if (nr->ctx.device) {
        if (nr->applyPipeline) {
            vkDestroyPipeline(nr->ctx.device, nr->applyPipeline, nullptr);
            nr->applyPipeline = VK_NULL_HANDLE;
        }
        if (nr->applyPipelineLayout) {
            vkDestroyPipelineLayout(nr->ctx.device, nr->applyPipelineLayout, nullptr);
            nr->applyPipelineLayout = VK_NULL_HANDLE;
        }
        if (nr->applySetLayout) {
            vkDestroyDescriptorSetLayout(nr->ctx.device, nr->applySetLayout, nullptr);
            nr->applySetLayout = VK_NULL_HANDLE;
        }
        if (nr->histSetLayout) {
            vkDestroyDescriptorSetLayout(nr->ctx.device, nr->histSetLayout, nullptr);
            nr->histSetLayout = VK_NULL_HANDLE;
        }
        if (nr->snapPipeline) {
            vkDestroyPipeline(nr->ctx.device, nr->snapPipeline, nullptr);
            nr->snapPipeline = VK_NULL_HANDLE;
        }
        if (nr->snapPipelineLayout) {
            vkDestroyPipelineLayout(nr->ctx.device, nr->snapPipelineLayout, nullptr);
            nr->snapPipelineLayout = VK_NULL_HANDLE;
        }
        if (nr->snapSetLayout) {
            vkDestroyDescriptorSetLayout(nr->ctx.device, nr->snapSetLayout, nullptr);
            nr->snapSetLayout = VK_NULL_HANDLE;
        }
        if (nr->accPipeline) {
            vkDestroyPipeline(nr->ctx.device, nr->accPipeline, nullptr);
            nr->accPipeline = VK_NULL_HANDLE;
        }
        if (nr->accPipelineLayout) {
            vkDestroyPipelineLayout(nr->ctx.device, nr->accPipelineLayout, nullptr);
            nr->accPipelineLayout = VK_NULL_HANDLE;
        }
        if (nr->accSetLayout) {
            vkDestroyDescriptorSetLayout(nr->ctx.device, nr->accSetLayout, nullptr);
            nr->accSetLayout = VK_NULL_HANDLE;
        }
        if (nr->currentPipeline) {
            vkDestroyPipeline(nr->ctx.device, nr->currentPipeline, nullptr);
            nr->currentPipeline = VK_NULL_HANDLE;
        }
        if (nr->currentPipelineLayout) {
            vkDestroyPipelineLayout(nr->ctx.device, nr->currentPipelineLayout, nullptr);
            nr->currentPipelineLayout = VK_NULL_HANDLE;
        }
        if (nr->currentSetLayout) {
            vkDestroyDescriptorSetLayout(nr->ctx.device, nr->currentSetLayout, nullptr);
            nr->currentSetLayout = VK_NULL_HANDLE;
        }
        if (nr->descPool) {
            vkDestroyDescriptorPool(nr->ctx.device, nr->descPool, nullptr);
            nr->descPool = VK_NULL_HANDLE;
            for (int s = 0; s < 2; ++s)
                for (int q = 0; q < 2; ++q)
                    nr->applySet[s][q] = nr->accSet[s][q] = nr->snapSet[s][q] = VK_NULL_HANDLE;
            nr->histSet[0] = nr->histSet[1] = VK_NULL_HANDLE;
            nr->currentSet = VK_NULL_HANDLE;
        }
        if (nr->linearSampler) {
            vkDestroySampler(nr->ctx.device, nr->linearSampler, nullptr);
            nr->linearSampler = VK_NULL_HANDLE;
        }
        if (nr->colourView) {
            vkDestroyImageView(nr->ctx.device, nr->colourView, nullptr);
            nr->colourView = VK_NULL_HANDLE;
        }
        if (nr->depthView) {
            vkDestroyImageView(nr->ctx.device, nr->depthView, nullptr);
            nr->depthView = VK_NULL_HANDLE;
        }
        if (nr->motionView) {
            vkDestroyImageView(nr->ctx.device, nr->motionView, nullptr);
            nr->motionView = VK_NULL_HANDLE;
        }
        for (int s = 0; s < 2; ++s) {
            if (nr->out[s].handle)
                nr->ctx.destroy(nr->out[s]);
            if (nr->in[s].handle)
                nr->ctx.destroy(nr->in[s]);
            for (int q = 0; q < 2; ++q)
                if (nr->acc[s][q].handle)
                    nr->ctx.destroy(nr->acc[s][q]);
        }
        for (int i = 0; i < 2; ++i) {
            if (nr->editHist[i].handle)
                nr->ctx.destroy(nr->editHist[i]);
            if (nr->prevColour[i].handle)
                nr->ctx.destroy(nr->prevColour[i]);
        }
        if (nr->cur.handle)
            nr->ctx.destroy(nr->cur);
        if (nr->snapDepth.handle)
            nr->ctx.destroy(nr->snapDepth);
        if (nr->snapMotion.handle)
            nr->ctx.destroy(nr->snapMotion);
        for (int i = 0; i < 3; ++i)
            if (nr->fences[i]) {
                vkDestroyFence(nr->ctx.device, nr->fences[i], nullptr);
                nr->fences[i] = VK_NULL_HANDLE;
            }
        for (int i = 0; i < 2; ++i)
            if (nr->jobFences[i]) {
                vkDestroyFence(nr->ctx.device, nr->jobFences[i], nullptr);
                nr->jobFences[i] = VK_NULL_HANDLE;
            }
        if (nr->pool) {
            vkDestroyCommandPool(nr->ctx.device, nr->pool, nullptr);
            nr->pool = VK_NULL_HANDLE;
            for (int i = 0; i < 3; ++i)
                nr->cmds[i] = VK_NULL_HANDLE;
            for (int i = 0; i < 2; ++i)
                nr->jobCmds[i] = VK_NULL_HANDLE;
        }
        if (nr->timeline) {
            vkDestroySemaphore(nr->ctx.device, nr->timeline, nullptr);
            nr->timeline = VK_NULL_HANDLE;
        }
        if (nr->q0Timeline) {
            vkDestroySemaphore(nr->ctx.device, nr->q0Timeline, nullptr);
            nr->q0Timeline = VK_NULL_HANDLE;
        }
        if (nr->jobTimeline) {
            vkDestroySemaphore(nr->ctx.device, nr->jobTimeline, nullptr);
            nr->jobTimeline = VK_NULL_HANDLE;
        }
        if (nr->colourImage) {
            vkDestroyImage(nr->ctx.device, nr->colourImage, nullptr);
            nr->colourImage = VK_NULL_HANDLE;
        }
        if (nr->colourMem) {
            vkFreeMemory(nr->ctx.device, nr->colourMem, nullptr);
            nr->colourMem = VK_NULL_HANDLE;
        }
        if (nr->depthImage) {
            vkDestroyImage(nr->ctx.device, nr->depthImage, nullptr);
            nr->depthImage = VK_NULL_HANDLE;
        }
        if (nr->depthMem) {
            vkFreeMemory(nr->ctx.device, nr->depthMem, nullptr);
            nr->depthMem = VK_NULL_HANDLE;
        }
        if (nr->motionImage) {
            vkDestroyImage(nr->ctx.device, nr->motionImage, nullptr);
            nr->motionImage = VK_NULL_HANDLE;
        }
        if (nr->motionMem) {
            vkFreeMemory(nr->ctx.device, nr->motionMem, nullptr);
            nr->motionMem = VK_NULL_HANDLE;
        }
        if (nr->netCtx.device) {
            if (nr->netColour.handle)
                nr->netCtx.destroy(nr->netColour);
            if (nr->netMotion.handle)
                nr->netCtx.destroy(nr->netMotion);
            if (nr->netDepth.handle)
                nr->netCtx.destroy(nr->netDepth);
            destroy_stage(nr->ctx.device, nr->upA);
            destroy_stage(nr->ctx.device, nr->downA);
            destroy_stage(nr->netCtx.device, nr->upB);
            destroy_stage(nr->netCtx.device, nr->downB);
            if (nr->relayCtxPool) {
                vkDestroyCommandPool(nr->ctx.device, nr->relayCtxPool, nullptr);
                nr->relayCtxPool = VK_NULL_HANDLE;
                nr->relayCtxCmd = VK_NULL_HANDLE;
            }
            if (nr->relayNetPool) {
                vkDestroyCommandPool(nr->netCtx.device, nr->relayNetPool, nullptr);
                nr->relayNetPool = VK_NULL_HANDLE;
                nr->relayNetCmd = VK_NULL_HANDLE;
            }
            if (nr->relayNetFence) {
                vkDestroyFence(nr->netCtx.device, nr->relayNetFence, nullptr);
                nr->relayNetFence = VK_NULL_HANDLE;
            }
            nr->netCtx.destroy();
        }
        nr->ctx.destroy();
    }
    close_handle(nr->colourHandle);
    close_handle(nr->depthHandle);
    close_handle(nr->motionHandle);
    close_handle(nr->fenceHandle);
    if (nr->fence) {
        nr->fence->Release();
        nr->fence = nullptr;
    }
    if (nr->copyIn) {
        nr->copyIn->Release();
        nr->copyIn = nullptr;
    }
    if (nr->copyOut) {
        nr->copyOut->Release();
        nr->copyOut = nullptr;
    }
    for (int i = 0; i < 3; ++i)
        if (nr->copyAlloc[i]) {
            nr->copyAlloc[i]->Release();
            nr->copyAlloc[i] = nullptr;
        }
    if (nr->bridgeColour) {
        nr->bridgeColour->Release();
        nr->bridgeColour = nullptr;
    }
    if (nr->bridgeDepth) {
        nr->bridgeDepth->Release();
        nr->bridgeDepth = nullptr;
    }
    if (nr->bridgeMotion) {
        nr->bridgeMotion->Release();
        nr->bridgeMotion = nullptr;
    }
    if (nr->callerColour) {
        nr->callerColour->Release();
        nr->callerColour = nullptr;
    }
    if (nr->callerDepth) {
        nr->callerDepth->Release();
        nr->callerDepth = nullptr;
    }
    if (nr->callerMotion) {
        nr->callerMotion->Release();
        nr->callerMotion = nullptr;
    }
    if (nr->queue) {
        nr->queue->Release();
        nr->queue = nullptr;
    }
}

// The game's card listed under a second DXGI LUID resolves to the game's own Vulkan device: a relay there only
// costs the copies.
bool wants_network_gpu(AcuNr* nr, const std::vector<VulkanGpu>& gpus) {
    if (luid_is_zero(nr->networkLuid) || same_luid(nr->networkLuid, nr->adapterLuid))
        return false;
    const uint8_t* asked = reinterpret_cast<const uint8_t*>(&nr->networkLuid);
    const VulkanGpu* net = pick_vulkan_gpu(gpus, asked, dxgi_pci_id(nr->networkLuid));
    if (!net || std::memcmp(net->luid, nr->ctx.luid, VK_LUID_SIZE) != 0)
        return true;
    append_log(nr->logPath, "red pedida en " + luid_hex(asked) + ", la misma GPU del juego (" + net->name + "): sin relé");
    return false;
}

void worker_main(AcuNr* nr) {
    try {
        const std::vector<VulkanGpu> gpus = list_vulkan_gpus();
        nr->ctx.want_luid = true;
        choose_vulkan_luid(nr, gpus);
        const bool wantNet = wants_network_gpu(nr, gpus);
        nr->relay = wantNet || force_relay_env();
        if (wantNet)
            append_log(nr->logPath,
                "relé: red en " + luid_hex(reinterpret_cast<const uint8_t*>(&nr->networkLuid)) + ", juego en " +
                    luid_hex(reinterpret_cast<const uint8_t*>(&nr->adapterLuid)));
        else if (nr->relay)
            append_log(nr->logPath, "relé: ACU_NR_FORCE_RELAY=1, red en otro dispositivo de la GPU del juego");
        nr->ctx.timeline_semaphore = true;
        nr->ctx.async_compute = true;
        nr->ctx.plain = nr->relay;
        nr->ctx.queue_priority_request = queue_priority_name(nr->queuePriority);
        nr->ctx.extra_extensions = {
            VK_KHR_EXTERNAL_MEMORY_WIN32_EXTENSION_NAME, VK_KHR_EXTERNAL_SEMAPHORE_WIN32_EXTENSION_NAME};
        try {
            nr->ctx.create();
        } catch (...) {
            log_vulkan_devices(nr, gpus);
            throw;
        }
        auto getProps = reinterpret_cast<PFN_vkGetMemoryWin32HandlePropertiesKHR>(
            vkGetDeviceProcAddr(nr->ctx.device, "vkGetMemoryWin32HandlePropertiesKHR"));
        auto importSem = reinterpret_cast<PFN_vkImportSemaphoreWin32HandleKHR>(
            vkGetDeviceProcAddr(nr->ctx.device, "vkImportSemaphoreWin32HandleKHR"));
        if (!getProps || !importSem)
            throw std::runtime_error("the driver does not resolve the win32 external memory/semaphore entry points");
        import_shared(nr->ctx, getProps, nr->colourHandle, nr->width, nr->height, kColourFormat, kColourUsage,
            &nr->colourImage, &nr->colourMem);
        close_handle(nr->colourHandle);
        import_shared(nr->ctx, getProps, nr->depthHandle, nr->width, nr->height, kDepthFormat, kAuxUsage,
            &nr->depthImage, &nr->depthMem);
        close_handle(nr->depthHandle);
        import_shared(nr->ctx, getProps, nr->motionHandle, nr->width, nr->height, kMotionFormat, kAuxUsage,
            &nr->motionImage, &nr->motionMem);
        close_handle(nr->motionHandle);
        VkImage imgs[3] = {nr->colourImage, nr->depthImage, nr->motionImage};
        settle_imported(nr->ctx, imgs);
        nr->timeline = import_timeline(nr->ctx.device, importSem, nr->fenceHandle);
        close_handle(nr->fenceHandle);
        if (nr->relay) {
            const LUID& netLuid = wantNet ? nr->networkLuid : nr->adapterLuid;
            const uint8_t* asked = reinterpret_cast<const uint8_t*>(&netLuid);
            const VulkanGpu* netGpu = pick_vulkan_gpu(gpus, asked, dxgi_pci_id(netLuid));
            if (!netGpu && wantNet) {
                const std::string name = dxgi_adapter_name(netLuid);
                append_log(nr->logPath, "red remota pedida: " + luid_hex(asked));
                log_vulkan_devices(nr, gpus);
                throw std::runtime_error(
                    "no Vulkan device for the network GPU (" + (name.empty() ? luid_hex(asked) : name) + ")");
            }
            // Harness on a Radeon iGPU (RDNA 2): the network compiled for 3.5 minutes, then the process crashed.
            if (netGpu && wantNet && netGpu->type == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU)
                throw std::runtime_error(
                    "the network GPU (" + netGpu->name + ") is integrated: pick a discrete RDNA 3 or RDNA 4 card");
            if (netGpu && std::memcmp(netGpu->luid, asked, VK_LUID_SIZE) != 0)
                append_log(nr->logPath, "red " + luid_hex(asked) + " no está en Vulkan; uso " + netGpu->name +
                    " luid " + luid_hex(netGpu->luid) + " (mismo id PCI)");
            std::memcpy(nr->netCtx.luid, netGpu ? netGpu->luid : nr->ctx.luid, VK_LUID_SIZE);
            nr->netCtx.want_luid = true;
            nr->netCtx.timeline_semaphore = true;
            nr->netCtx.queue_priority_request = queue_priority_name(nr->queuePriority);
            const std::string netName = netGpu ? netGpu->name : dxgi_adapter_name(netLuid);
            try {
                nr->netCtx.create();
            } catch (const std::exception& e) {
                log_vulkan_devices(nr, gpus);
                throw std::runtime_error("no Vulkan device for the network GPU (" + netName + "): " + e.what());
            } catch (...) {
                log_vulkan_devices(nr, gpus);
                throw std::runtime_error("no Vulkan device for the network GPU (" + netName + ")");
            }
            check_net_format(nr->netCtx.physical, kNetColourFormat, "VK_FORMAT_R32G32B32A32_SFLOAT");
            check_net_format(nr->netCtx.physical, kEditFormat, "VK_FORMAT_R16G16B16A16_SFLOAT");
            check_net_format(nr->netCtx.physical, kColourFormat, "VK_FORMAT_R8G8B8A8_UNORM");
        }
        nrvk::Context& runCtx = nr->relay ? nr->netCtx : nr->ctx;
        nr::HostDevice host;
        host.instance = runCtx.instance;
        host.physical = runCtx.physical;
        host.device = runCtx.device;
        host.queue = nr->relay ? runCtx.queue : runCtx.queue2;
        host.queue_family = runCtx.family;
        std::string root = to_utf8(nr->root);
        nr::RuntimeConfig config;
        config.root = root;
        config.width = nr->netW;
        config.height = nr->netH;
        config.colour_format = kNetColourFormat;
        config.motion_point = true;
        config.reuse = false;
        config.network = nr->network;
        nr::TemporalConfig temporal;
        temporal.enable = true;
        temporal.shaders = root + "/dlssnr-amd/shaders/temporal";
        nr->runtime = std::make_unique<nr::Runtime>(host, config, nr::ControlMaskConfig{}, temporal);
        build_async(nr);
        if (nr->relay)
            build_relay(nr);
        warm_up(runCtx, nr->runtime.get(), nr->netW, nr->netH);
        build_ring(nr);
        nr->warmupSecs = secs_since(nr->start);
        if (nr->relay) {
            const double mb = double(nr->upDepthOff + nr->upDepthBytes + nr->downColourBytes) / 1048576.0;
            char rb[192]{};
            std::snprintf(rb, sizeof rb, "red en %s (relé por memoria del host, %.1f MB por trabajo)",
                nr->netCtx.gpu_name.c_str(), mb);
            append_log(nr->logPath, rb);
        }
        append_log(nr->logPath, "lista (warm-up " + std::to_string(nr->warmupSecs) + " s), red " +
            std::string(nr->network == 1 ? "small" : "original") + ", cola " + nr->ctx.queue_priority);
        nr->state.store(ACU_NR_READY);
    } catch (const std::exception& e) {
        fail_nr(nr, e.what());
    } catch (...) {
        fail_nr(nr, "unknown build failure");
    }
    bool drop = false;
    {
        std::lock_guard<std::mutex> lk(nr->finishMutex);
        nr->finished = true;
        drop = nr->abandoned;
    }
    if (drop) {
        release_gpu(nr);
        delete nr;
    }
}

} // namespace

AcuNr* acu_nr_create(ID3D12CommandQueue* queue, const AcuNrConfig* config) {
    if (!queue || !config || !config_size_supported(config->size) || !config->root || !config->colour ||
        !config->depth || !config->motion || !config->width || !config->height)
        return nullptr;
    std::unique_ptr<AcuNr> nr(new AcuNr());
    nr->root = config->root;
    if (config->logPath)
        nr->logPath = config->logPath;
    nr->width = config->width;
    nr->height = config->height;
    nr->reuseEvery = config->reuseEvery;
    nr->network = config->network;
    nr->queuePriority = config_queue_priority(config);
    nr->networkLuid = config_network_luid(config);
    NetSize picked = pick_network_size(config->width, config->height, config->networkWidth, config->networkHeight);
    nr->netW = picked.w;
    nr->netH = picked.h;
    nr->start = std::chrono::steady_clock::now();
    config->colour->AddRef();
    nr->callerColour = config->colour;
    config->depth->AddRef();
    nr->callerDepth = config->depth;
    config->motion->AddRef();
    nr->callerMotion = config->motion;
    ID3D12Device* device = nullptr;
    if (FAILED(queue->GetDevice(IID_PPV_ARGS(&device))) || !device) {
        release_gpu(nr.get());
        return nullptr;
    }
    nr->adapterLuid = device->GetAdapterLuid();
    ID3D12Fence* fence = nullptr;
    HANDLE shared = nullptr;
    bool ok = create_bridge_textures(device, nr->width, nr->height, nr.get());
    if (ok)
        ok = SUCCEEDED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&fence))) && fence &&
            SUCCEEDED(device->CreateSharedHandle(fence, nullptr, GENERIC_ALL, nullptr, &shared)) && shared;
    for (int i = 0; ok && i < 3; ++i)
        ok = SUCCEEDED(device->CreateCommandAllocator(
                   D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&nr->copyAlloc[i]))) &&
            nr->copyAlloc[i];
    if (ok)
        ok = SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, nr->copyAlloc[0], nullptr,
                   IID_PPV_ARGS(&nr->copyIn))) &&
            nr->copyIn && SUCCEEDED(nr->copyIn->Close());
    if (ok)
        ok = SUCCEEDED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, nr->copyAlloc[0], nullptr,
                   IID_PPV_ARGS(&nr->copyOut))) &&
            nr->copyOut && SUCCEEDED(nr->copyOut->Close());
    device->Release();
    if (!ok) {
        if (shared)
            CloseHandle(shared);
        if (fence)
            fence->Release();
        release_gpu(nr.get());
        return nullptr;
    }
    queue->AddRef();
    nr->queue = queue;
    nr->fence = fence;
    nr->fenceHandle = shared;
    append_log(nr->logPath,
        "create " + std::to_string(nr->width) + "x" + std::to_string(nr->height) + " red " +
            std::to_string(nr->netW) + "x" + std::to_string(nr->netH) +
            " reuse=" + std::to_string(nr->reuseEvery));
    AcuNr* out = nr.release();
    try {
        out->worker = std::thread(worker_main, out);
    } catch (...) {
        release_gpu(out);
        delete out;
        return nullptr;
    }
    return out;
}

int acu_nr_state(AcuNr* nr) {
    if (!nr)
        return ACU_NR_FAILED;
    return nr->state.load();
}

const char* acu_nr_status(AcuNr* nr) {
    static const char* nullStatus = "error: null";
    if (!nr)
        return nullStatus;
    std::lock_guard<std::mutex> lk(nr->statusMutex);
    int s = nr->state.load();
    if (s == ACU_NR_BUILDING) {
        nr->statusText = "compilando la red (" + std::to_string(secs_since(nr->start)) + " s)";
        return nr->statusText.c_str();
    }
    if (s == ACU_NR_FAILED) {
        nr->statusText = nr->error.empty() ? "error" : nr->error;
        return nr->statusText.c_str();
    }
    if (!nr->frames) {
        nr->statusText = "lista (warm-up " + std::to_string(nr->warmupSecs) + " s)";
        return nr->statusText.c_str();
    }
    float ms = nr->relay ? nr->netMs.load() : (nr->runtime ? nr->runtime->average_gpu_ms() : 0.0f);
    char lat[32]{};
    std::string latS = latency_text(nr->latSum, nr->latCount, lat, sizeof lat);
    char b[256]{};
    if (nr->relay)
        std::snprintf(b, sizeof b, "activa a %ux%u (relé %s), GPU %.1f ms, latencia %s cuadros", nr->netW,
            nr->netH, nr->netCtx.gpu_name.c_str(), double(ms), latS.c_str());
    else
        std::snprintf(b, sizeof b, "activa a %ux%u (asíncrona), GPU %.1f ms, latencia %s cuadros", nr->netW,
            nr->netH, double(ms), latS.c_str());
    nr->statusText = b;
    return nr->statusText.c_str();
}

int acu_nr_run(AcuNr* nr, const AcuNrFrame* frame) {
    if (!nr || !frame || frame->size < offsetof(AcuNrFrame, reject) || frame->size > sizeof(AcuNrFrame))
        return 0;
    if (nr->state.load() != ACU_NR_READY)
        return 0;
    if (nr->relay && nr->relayFailed.load()) {
        std::string msg;
        {
            std::lock_guard<std::mutex> lk(nr->relayMutex);
            msg = nr->relayError;
        }
        fail_nr(nr, msg.empty() ? "relay failed" : msg);
        return 0;
    }
    uint64_t t = nr->frames;
    uint64_t slot = t % 3;
    VkFence fence = nr->fences[slot];
    VkResult w = vkWaitForFences(nr->ctx.device, 1, &fence, VK_TRUE, 2000000000ull);
    if (w != VK_SUCCESS) {
        fail_nr(nr, "a previous network submit never completed");
        return 0;
    }
    vkResetFences(nr->ctx.device, 1, &fence);
    if (!wait_slot_copies(nr, slot)) {
        fail_nr(nr, "a previous copy-out never completed");
        return 0;
    }
    if (FAILED(nr->copyAlloc[slot]->Reset())) {
        fail_nr(nr, "could not reset a copy allocator");
        return 0;
    }
    if (FAILED(nr->copyIn->Reset(nr->copyAlloc[slot], nullptr))) {
        fail_nr(nr, "could not reset the copy-in list");
        return 0;
    }
    record_copy_in(nr);
    if (FAILED(nr->copyIn->Close())) {
        fail_nr(nr, "could not close the copy-in list");
        return 0;
    }
    ID3D12CommandList* inLists[1] = {nr->copyIn};
    nr->queue->ExecuteCommandLists(1, inLists);
    if (nr->jobInFlight) {
        uint64_t reached = 0;
        if (vkGetSemaphoreCounterValue(nr->ctx.device, nr->jobTimeline, &reached) == VK_SUCCESS &&
            reached >= nr->jobTarget) {
            nr->jobInFlight = false;
            if (!nr->jobDiscard) {
                nr->applied = nr->jobSlot;
                nr->appliedJob = nr->jobTarget;
                nr->latSum += t - nr->jobLaunchFrame;
                ++nr->latCount;
            }
        }
    }
    if (frame->reset) {
        nr->applied = -1;
        if (nr->jobInFlight)
            nr->jobDiscard = true;
        nr->needReset = true;
    }
    bool appliedThisFrame = nr->applied != -1;
    uint64_t every = nr->reuseEvery > 1 ? uint64_t(nr->reuseEvery) : 1;
    bool launch =
        !nr->jobInFlight && (nr->applied == -1 || nr->needReset || t - nr->lastLaunch >= every);
    int p = nr->applied == -1 ? 0 : 1 - nr->applied;
    bool hasHistory = nr->applied != -1 && !nr->needReset;
    VkCommandBuffer cmd = nr->cmds[slot];
    if (vkResetCommandBuffer(cmd, 0) != VK_SUCCESS) {
        fail_nr(nr, "could not reset a command buffer");
        return 0;
    }
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &bi) != VK_SUCCESS) {
        fail_nr(nr, "could not begin a command buffer");
        return 0;
    }
    VkImage imgs[3] = {nr->colourImage, nr->depthImage, nr->motionImage};
    try {
        mem_barrier(cmd);
        ownership(cmd, imgs, nr->ctx.family, true);
        if (nr->applied != -1) {
            record_accumulate(nr, cmd, nr->applied, frame);
            nr->pp[nr->applied] = 1 - nr->pp[nr->applied];
            mem_barrier(cmd);
        }
        if (nr->jobInFlight && !nr->jobDiscard) {
            record_accumulate(nr, cmd, nr->jobSlot, frame);
            nr->pp[nr->jobSlot] = 1 - nr->pp[nr->jobSlot];
            mem_barrier(cmd);
        }
        if (launch) {
            record_snapshot(nr, cmd, p, hasHistory ? 1u : 0u);
            nr->slotJitterX[p] = frame->jitterX;
            nr->slotJitterY[p] = frame->jitterY;
            mem_barrier(cmd);
            clear_slot_motion(nr, cmd, p);
            mem_barrier(cmd);
            if (nr->relay) {
                copy_image_to_up(nr, cmd, p);
                barrier_host_read(cmd);
            }
        }
        if (nr->applied != -1) {
            record_current(nr, cmd);
            mem_barrier(cmd);
            record_apply(nr, cmd, frame);
        }
    } catch (const std::exception& e) {
        fail_nr(nr, e.what());
        return 0;
    } catch (...) {
        fail_nr(nr, "record failed");
        return 0;
    }
    ownership(cmd, imgs, nr->ctx.family, false);
    if (vkEndCommandBuffer(cmd) != VK_SUCCESS) {
        fail_nr(nr, "could not close the command buffer");
        return 0;
    }
    uint64_t ready = nr->fenceValue + 1;
    uint64_t done = nr->fenceValue + 2;
    if (FAILED(nr->queue->Signal(nr->fence, ready))) {
        fail_nr(nr, "the D3D12 queue refused a signal");
        return 0;
    }
    nr->fenceValue = done;
    uint64_t q0Sig = ++nr->q0Value;
    VkSemaphore waitSems[2] = {nr->timeline, nr->jobTimeline};
    uint64_t waitVals[2] = {ready, nr->appliedJob};
    VkSemaphore sigSems[2] = {nr->timeline, nr->q0Timeline};
    uint64_t sigVals[2] = {done, q0Sig};
    VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    ts.waitSemaphoreValueCount = nr->appliedJob > 0 ? 2u : 1u;
    ts.pWaitSemaphoreValues = waitVals;
    ts.signalSemaphoreValueCount = 2;
    ts.pSignalSemaphoreValues = sigVals;
    VkPipelineStageFlags waitStages[2] = {VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT};
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.pNext = &ts;
    si.waitSemaphoreCount = nr->appliedJob > 0 ? 2u : 1u;
    si.pWaitSemaphores = waitSems;
    si.pWaitDstStageMask = waitStages;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 2;
    si.pSignalSemaphores = sigSems;
    if (submit_locked(nr, nr->ctx.queue, &si, fence) != VK_SUCCESS) {
        if (SUCCEEDED(nr->queue->Signal(nr->fence, done)))
            nr->queue->Wait(nr->fence, done);
        fail_nr(nr, "vkQueueSubmit failed");
        return 0;
    }
    if (launch) {
        uint64_t js = nr->jobValue % 2;
        VkFence jfence = nr->jobFences[js];
        VkResult jw = vkWaitForFences(nr->ctx.device, 1, &jfence, VK_TRUE, 2000000000ull);
        if (jw != VK_SUCCESS) {
            fail_nr(nr, "a previous network job never completed");
            return 0;
        }
        vkResetFences(nr->ctx.device, 1, &jfence);
        VkCommandBuffer jcmd = nr->jobCmds[js];
        if (vkResetCommandBuffer(jcmd, 0) != VK_SUCCESS) {
            fail_nr(nr, "could not reset a job command buffer");
            return 0;
        }
        uint64_t jobSig = ++nr->jobValue;
        if (nr->relay) {
            AcuNr::RelayJob job{};
            job.q0Sig = q0Sig;
            job.jobSig = jobSig;
            job.slot = p;
            job.fence = js;
            job.reset = nr->needReset || !hasHistory;
            job.depthInverted = frame->depthInverted;
            job.intensity = frame->intensity;
            {
                std::lock_guard<std::mutex> lk(nr->relayMutex);
                nr->relayJob = job;
                nr->relayPending = true;
            }
            nr->relayCv.notify_one();
        } else {
            VkCommandBufferBeginInfo jbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            jbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            if (vkBeginCommandBuffer(jcmd, &jbi) != VK_SUCCESS) {
                fail_nr(nr, "could not begin a job command buffer");
                return 0;
            }
            try {
                mem_barrier(jcmd);
                record_job_engine(nr, jcmd, p, hasHistory, frame);
            } catch (const std::exception& e) {
                fail_nr(nr, e.what());
                return 0;
            } catch (...) {
                fail_nr(nr, "job record failed");
                return 0;
            }
            if (vkEndCommandBuffer(jcmd) != VK_SUCCESS) {
                fail_nr(nr, "could not close the job command buffer");
                return 0;
            }
            VkTimelineSemaphoreSubmitInfo jts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
            jts.waitSemaphoreValueCount = 1;
            jts.pWaitSemaphoreValues = &q0Sig;
            jts.signalSemaphoreValueCount = 1;
            jts.pSignalSemaphoreValues = &jobSig;
            VkPipelineStageFlags jstage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
            VkSubmitInfo jsi{VK_STRUCTURE_TYPE_SUBMIT_INFO};
            jsi.pNext = &jts;
            jsi.waitSemaphoreCount = 1;
            jsi.pWaitSemaphores = &nr->q0Timeline;
            jsi.pWaitDstStageMask = &jstage;
            jsi.commandBufferCount = 1;
            jsi.pCommandBuffers = &jcmd;
            jsi.signalSemaphoreCount = 1;
            jsi.pSignalSemaphores = &nr->jobTimeline;
            if (vkQueueSubmit(nr->ctx.queue2, 1, &jsi, jfence) != VK_SUCCESS) {
                fail_nr(nr, "vkQueueSubmit failed for a network job");
                return 0;
            }
        }
        nr->jobTarget = jobSig;
        nr->jobInFlight = true;
        nr->jobSlot = p;
        nr->jobDiscard = false;
        nr->jobLaunchFrame = t;
        nr->lastLaunch = t;
        nr->needReset = false;
    }
    if (FAILED(nr->queue->Wait(nr->fence, done))) {
        fail_nr(nr, "the D3D12 queue refused to wait for the network");
        return 0;
    }
    if (FAILED(nr->copyOut->Reset(nr->copyAlloc[slot], nullptr))) {
        fail_nr(nr, "could not reset the copy-out list");
        return 0;
    }
    record_copy_out(nr);
    if (FAILED(nr->copyOut->Close())) {
        fail_nr(nr, "could not close the copy-out list");
        return 0;
    }
    ID3D12CommandList* outLists[1] = {nr->copyOut};
    nr->queue->ExecuteCommandLists(1, outLists);
    if (FAILED(nr->queue->Signal(nr->fence, ++nr->fenceValue))) {
        fail_nr(nr, "the D3D12 queue refused a copy-out signal");
        return 0;
    }
    nr->copyValues[slot] = nr->fenceValue;
    float temporal = frame_temporal(frame);
    if (appliedThisFrame && temporal > 0.0f) {
        nr->histIdx = 1 - nr->histIdx;
        nr->histValid = true;
        nr->prevJitterX = frame->jitterX;
        nr->prevJitterY = frame->jitterY;
    } else {
        nr->histValid = false;
    }
    ++nr->frames;
    if (nr->frames % 600 == 0) {
        float ms = nr->relay ? nr->netMs.load() : nr->runtime->average_gpu_ms();
        char lat[32]{};
        std::string latS = latency_text(nr->latSum, nr->latCount, lat, sizeof lat);
        char b[192]{};
        if (nr->relay) {
            const uint64_t n = nr->relayWallCount.load();
            const double wms = n ? double(nr->relayWallUs.load()) / double(n) / 1000.0 : 0.0;
            std::snprintf(b, sizeof b, "runs=%llu jobs=%llu avg GPU %.1f ms latencia %s relevo %.1f ms",
                (unsigned long long)nr->frames, (unsigned long long)nr->jobValue, double(ms), latS.c_str(),
                wms);
        } else {
            std::snprintf(b, sizeof b, "runs=%llu jobs=%llu avg GPU %.1f ms latencia %s",
                (unsigned long long)nr->frames, (unsigned long long)nr->jobValue, double(ms), latS.c_str());
        }
        append_log(nr->logPath, b);
    }
    return 1;
}

void acu_nr_destroy(AcuNr* nr) {
    if (!nr)
        return;
    {
        std::lock_guard<std::mutex> lk(nr->finishMutex);
        if (!nr->finished) {
            nr->abandoned = true;
            if (nr->worker.joinable())
                nr->worker.detach();
            return;
        }
    }
    if (nr->worker.joinable())
        nr->worker.join();
    release_gpu(nr);
    delete nr;
}

