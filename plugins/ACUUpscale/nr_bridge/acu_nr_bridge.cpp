#define ACU_NR_BUILD
#include "acu_nr_bridge.h"
#include <windows.h>
#include <d3d12.h>
#include <dxgiformat.h>
#include <dxgi1_4.h>
#include "nrvk.hpp"
#include "nr_runtime.hpp"
#include "apply_delta_spv.h"
#include <atomic>
#include <chrono>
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
constexpr VkImageUsageFlags kColourUsage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT |
    VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
constexpr VkImageUsageFlags kAuxUsage =
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;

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

}  // namespace

struct AcuNr {
    std::wstring root;
    std::wstring logPath;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t reuseEvery = 0;
    uint32_t netW = 0;
    uint32_t netH = 0;
    bool scaled = false;
    nrvk::Context::Image netColour{};
    nrvk::Context::Image netRef{};
    nrvk::Context::Image netDepth{};
    nrvk::Context::Image netMotion{};
    VkImageView colourView = VK_NULL_HANDLE;
    VkImageView netOutView = VK_NULL_HANDLE;
    VkImageView netInView = VK_NULL_HANDLE;
    VkSampler applySampler = VK_NULL_HANDLE;
    VkDescriptorSetLayout applySetLayout = VK_NULL_HANDLE;
    VkPipelineLayout applyPipelineLayout = VK_NULL_HANDLE;
    VkPipeline applyPipeline = VK_NULL_HANDLE;
    VkDescriptorPool applyPool = VK_NULL_HANDLE;
    VkDescriptorSet applySet = VK_NULL_HANDLE;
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
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandBuffer cmds[3]{};
    VkFence fences[3]{};
    uint64_t frames = 0;
    std::unique_ptr<nr::Runtime> runtime;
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

void warm_up(AcuNr* nr) {
    // Private images: the game writes the shared ones concurrently.
    nrvk::Context::Image privColour = nr->ctx.image(nr->netW, nr->netH, kColourFormat, true, true, true);
    nrvk::Context::Image privDepth = nr->ctx.image(nr->netW, nr->netH, kDepthFormat, true, true, false);
    nrvk::Context::Image privMotion = nr->ctx.image(nr->netW, nr->netH, kMotionFormat, true, true, false);
    try {
        nr::EngineFrame ef;
        ef.colour.image = privColour.handle;
        ef.colour.format = kColourFormat;
        ef.colour.width = nr->netW;
        ef.colour.height = nr->netH;
        ef.colour.before = privColour.layout;
        ef.colour.after = privColour.layout;
        ef.colour.usage = kColourUsage;
        ef.motion.image = privMotion.handle;
        ef.motion.format = kMotionFormat;
        ef.motion.width = nr->netW;
        ef.motion.height = nr->netH;
        ef.motion.before = privMotion.layout;
        ef.motion.after = privMotion.layout;
        ef.motion.usage = kAuxUsage;
        ef.depth.image = privDepth.handle;
        ef.depth.format = kDepthFormat;
        ef.depth.width = nr->netW;
        ef.depth.height = nr->netH;
        ef.depth.before = privDepth.layout;
        ef.depth.after = privDepth.layout;
        ef.depth.usage = kAuxUsage;
        ef.motion_scale_x = 1.0f / float(nr->netW);
        ef.motion_scale_y = 1.0f / float(nr->netH);
        ef.reset = true;
        ef.feature = 1;
        nr::Controls c;
        c.intensity = 1.0f;
        c.reuse_every = nr->reuseEvery;
        nr->ctx.one_shot([&](VkCommandBuffer cmd) { nr->runtime->record_engine(cmd, ef, c); });
    } catch (...) {
        nr->ctx.destroy(privColour);
        nr->ctx.destroy(privDepth);
        nr->ctx.destroy(privMotion);
        throw;
    }
    nr->ctx.destroy(privColour);
    nr->ctx.destroy(privDepth);
    nr->ctx.destroy(privMotion);
}

void check_net_format(VkPhysicalDevice physical, VkFormat format, const char* name, bool needLinear) {
    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physical, format, &props);
    VkFormatFeatureFlags need =
        VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT |
        (needLinear ? VkFormatFeatureFlags(VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) : 0);
    if ((props.optimalTilingFeatures & need) != need)
        throw std::runtime_error(
            std::string("the GPU cannot blit ") + name + " for the network-size downscale");
}

VkImageView make_view(VkDevice device, VkImage image, VkFormat format) {
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(device, &vi, nullptr, &view) != VK_SUCCESS)
        throw std::runtime_error("could not create an apply-pass image view");
    return view;
}

struct ApplyPush {
    uint32_t w, h;
    float invW, invH;
};

void build_apply(AcuNr* nr) {
    VkDevice device = nr->ctx.device;
    nr->colourView = make_view(device, nr->colourImage, kColourFormat);
    nr->netOutView = make_view(device, nr->netColour.handle, kColourFormat);
    nr->netInView = make_view(device, nr->netRef.handle, kColourFormat);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.unnormalizedCoordinates = VK_FALSE;
    if (vkCreateSampler(device, &si, nullptr, &nr->applySampler) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass sampler");
    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[2].binding = 2;
    bindings[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[2].descriptorCount = 1;
    bindings[2].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings = bindings;
    if (vkCreateDescriptorSetLayout(device, &li, nullptr, &nr->applySetLayout) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass descriptor layout");
    VkPushConstantRange push{};
    push.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    push.size = sizeof(ApplyPush);
    VkPipelineLayoutCreateInfo pi{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pi.setLayoutCount = 1;
    pi.pSetLayouts = &nr->applySetLayout;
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
    VkDescriptorPoolSize sizes[2]{};
    sizes[0].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    sizes[0].descriptorCount = 1;
    sizes[1].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    sizes[1].descriptorCount = 2;
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = 1;
    dpi.poolSizeCount = 2;
    dpi.pPoolSizes = sizes;
    if (vkCreateDescriptorPool(device, &dpi, nullptr, &nr->applyPool) != VK_SUCCESS)
        throw std::runtime_error("could not create the apply-pass descriptor pool");
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = nr->applyPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &nr->applySetLayout;
    if (vkAllocateDescriptorSets(device, &ai, &nr->applySet) != VK_SUCCESS)
        throw std::runtime_error("could not allocate the apply-pass descriptor set");
    VkDescriptorImageInfo colour{};
    colour.imageView = nr->colourView;
    colour.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo netOut{};
    netOut.sampler = nr->applySampler;
    netOut.imageView = nr->netOutView;
    netOut.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkDescriptorImageInfo netIn{};
    netIn.sampler = nr->applySampler;
    netIn.imageView = nr->netInView;
    netIn.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkWriteDescriptorSet writes[3]{};
    writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[0].dstSet = nr->applySet;
    writes[0].dstBinding = 0;
    writes[0].descriptorCount = 1;
    writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    writes[0].pImageInfo = &colour;
    writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[1].dstSet = nr->applySet;
    writes[1].dstBinding = 1;
    writes[1].descriptorCount = 1;
    writes[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[1].pImageInfo = &netOut;
    writes[2].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    writes[2].dstSet = nr->applySet;
    writes[2].dstBinding = 2;
    writes[2].descriptorCount = 1;
    writes[2].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    writes[2].pImageInfo = &netIn;
    vkUpdateDescriptorSets(device, 3, writes, 0, nullptr);
}

void build_scaled(AcuNr* nr) {
    check_net_format(nr->ctx.physical, kColourFormat, "VK_FORMAT_R8G8B8A8_UNORM", true);
    check_net_format(nr->ctx.physical, kDepthFormat, "VK_FORMAT_R32_SFLOAT", false);
    check_net_format(nr->ctx.physical, kMotionFormat, "VK_FORMAT_R16G16_SFLOAT", true);
    // ctx.image settles a sampled image to SHADER_READ_ONLY_OPTIMAL; the scaled path keeps GENERAL.
    nr->netColour = nr->ctx.image(nr->netW, nr->netH, kColourFormat, true, false, true);
    nr->ctx.transition(nr->netColour, VK_IMAGE_LAYOUT_GENERAL);
    nr->netRef = nr->ctx.image(nr->netW, nr->netH, kColourFormat, true, false, false);
    nr->ctx.transition(nr->netRef, VK_IMAGE_LAYOUT_GENERAL);
    nr->netDepth = nr->ctx.image(nr->netW, nr->netH, kDepthFormat, true, false, true);
    nr->ctx.transition(nr->netDepth, VK_IMAGE_LAYOUT_GENERAL);
    nr->netMotion = nr->ctx.image(nr->netW, nr->netH, kMotionFormat, true, false, true);
    nr->ctx.transition(nr->netMotion, VK_IMAGE_LAYOUT_GENERAL);
    build_apply(nr);
}

void barrier_images(VkCommandBuffer cmd, VkImage* images, int count, VkPipelineStageFlags srcStage,
    VkAccessFlags srcAccess, VkPipelineStageFlags dstStage, VkAccessFlags dstAccess) {
    VkImageMemoryBarrier b[4]{};
    for (int i = 0; i < count; ++i) {
        b[i].sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        b[i].oldLayout = b[i].newLayout = VK_IMAGE_LAYOUT_GENERAL;
        b[i].srcQueueFamilyIndex = b[i].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b[i].srcAccessMask = srcAccess;
        b[i].dstAccessMask = dstAccess;
        b[i].image = images[i];
        b[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    }
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, count, b);
}

void barrier_net(VkCommandBuffer cmd, AcuNr* nr, VkPipelineStageFlags srcStage, VkAccessFlags srcAccess,
    VkPipelineStageFlags dstStage, VkAccessFlags dstAccess) {
    VkImage images[4] = {nr->netColour.handle, nr->netRef.handle, nr->netDepth.handle, nr->netMotion.handle};
    barrier_images(cmd, images, 4, srcStage, srcAccess, dstStage, dstAccess);
}

void blit_full(VkCommandBuffer cmd, VkImage src, uint32_t srcW, uint32_t srcH, VkImage dst, uint32_t dstW,
    uint32_t dstH, VkFilter filter) {
    VkImageBlit r{};
    r.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.srcOffsets[0] = {0, 0, 0};
    r.srcOffsets[1] = {int32_t(srcW), int32_t(srcH), 1};
    r.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    r.dstOffsets[0] = {0, 0, 0};
    r.dstOffsets[1] = {int32_t(dstW), int32_t(dstH), 1};
    vkCmdBlitImage(cmd, src, VK_IMAGE_LAYOUT_GENERAL, dst, VK_IMAGE_LAYOUT_GENERAL, 1, &r, filter);
}

void record_downscale(AcuNr* nr, VkCommandBuffer cmd) {
    barrier_net(cmd, nr, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT);
    blit_full(cmd, nr->colourImage, nr->width, nr->height, nr->netColour.handle, nr->netW, nr->netH,
        VK_FILTER_LINEAR);
    blit_full(cmd, nr->depthImage, nr->width, nr->height, nr->netDepth.handle, nr->netW, nr->netH,
        VK_FILTER_NEAREST);
    blit_full(cmd, nr->motionImage, nr->width, nr->height, nr->netMotion.handle, nr->netW, nr->netH,
        VK_FILTER_LINEAR);
}

void record_net_ref_copy(AcuNr* nr, VkCommandBuffer cmd) {
    barrier_images(cmd, &nr->netColour.handle, 1, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT);
    VkImageCopy c{};
    c.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    c.extent = {nr->netW, nr->netH, 1};
    vkCmdCopyImage(cmd, nr->netColour.handle, VK_IMAGE_LAYOUT_GENERAL, nr->netRef.handle,
        VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    barrier_net(cmd, nr, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
}

void record_net_engine(AcuNr* nr, VkCommandBuffer cmd, const AcuNrFrame* frame) {
    nr::EngineFrame ef;
    ef.colour = colour_frame(nr->netColour.handle, kColourFormat, kColourUsage, nr->netW, nr->netH);
    ef.motion = colour_frame(nr->netMotion.handle, kMotionFormat,
        VkImageUsageFlags(kAuxUsage | VK_IMAGE_USAGE_STORAGE_BIT), nr->netW, nr->netH);
    ef.depth = colour_frame(nr->netDepth.handle, kDepthFormat,
        VkImageUsageFlags(kAuxUsage | VK_IMAGE_USAGE_STORAGE_BIT), nr->netW, nr->netH);
    ef.motion_scale_x = frame->motionScaleX;
    ef.motion_scale_y = frame->motionScaleY;
    ef.depth_inverted = frame->depthInverted != 0;
    ef.reset = frame->reset != 0 || nr->frames == 0;
    ef.feature = 1;
    nr::Controls c;
    c.intensity = frame->intensity;
    c.reuse_every = nr->reuseEvery;
    nr->runtime->record_engine(cmd, ef, c);
}

void record_apply_delta(AcuNr* nr, VkCommandBuffer cmd) {
    barrier_images(cmd, &nr->netColour.handle, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
    barrier_images(cmd, &nr->colourImage, 1, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->applyPipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, nr->applyPipelineLayout, 0, 1, &nr->applySet,
        0, nullptr);
    ApplyPush push{nr->width, nr->height, 1.0f / float(nr->width), 1.0f / float(nr->height)};
    vkCmdPushConstants(cmd, nr->applyPipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (nr->width + 7) / 8, (nr->height + 7) / 8, 1);
}

void record_apply_out(AcuNr* nr, VkCommandBuffer cmd) {
    barrier_images(cmd, &nr->colourImage, 1, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_ACCESS_SHADER_WRITE_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0);
}

void record_scaled_frame(AcuNr* nr, VkCommandBuffer cmd, const AcuNrFrame* frame) {
    record_downscale(nr, cmd);
    record_net_ref_copy(nr, cmd);
    record_net_engine(nr, cmd, frame);
    record_apply_delta(nr, cmd);
    record_apply_out(nr, cmd);
}

void record_direct_frame(AcuNr* nr, VkCommandBuffer cmd, const AcuNrFrame* frame) {
    nr::EngineFrame ef;
    ef.colour = colour_frame(nr->colourImage, kColourFormat, kColourUsage, nr->width, nr->height);
    ef.motion = colour_frame(nr->motionImage, kMotionFormat, kAuxUsage, nr->width, nr->height);
    ef.depth = colour_frame(nr->depthImage, kDepthFormat, kAuxUsage, nr->width, nr->height);
    ef.motion_scale_x = frame->motionScaleX;
    ef.motion_scale_y = frame->motionScaleY;
    ef.depth_inverted = frame->depthInverted != 0;
    ef.reset = frame->reset != 0 || nr->frames == 0;
    ef.feature = 1;
    nr::Controls c;
    c.intensity = frame->intensity;
    c.reuse_every = nr->reuseEvery;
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
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; // the first wait of each slot must pass without a prior submit
    for (int i = 0; i < 3; ++i)
        if (vkCreateFence(nr->ctx.device, &fi, nullptr, &nr->fences[i]) != VK_SUCCESS)
            throw std::runtime_error("could not create ring fences");
}

void release_gpu(AcuNr* nr) {
    if (nr->ctx.device)
        vkQueueWaitIdle(nr->ctx.queue);
    nr->runtime.reset();
    if (nr->ctx.device) {
        if (nr->applyPool) {
            vkDestroyDescriptorPool(nr->ctx.device, nr->applyPool, nullptr);
            nr->applyPool = VK_NULL_HANDLE;
            nr->applySet = VK_NULL_HANDLE;
        }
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
        if (nr->applySampler) {
            vkDestroySampler(nr->ctx.device, nr->applySampler, nullptr);
            nr->applySampler = VK_NULL_HANDLE;
        }
        if (nr->colourView) {
            vkDestroyImageView(nr->ctx.device, nr->colourView, nullptr);
            nr->colourView = VK_NULL_HANDLE;
        }
        if (nr->netOutView) {
            vkDestroyImageView(nr->ctx.device, nr->netOutView, nullptr);
            nr->netOutView = VK_NULL_HANDLE;
        }
        if (nr->netInView) {
            vkDestroyImageView(nr->ctx.device, nr->netInView, nullptr);
            nr->netInView = VK_NULL_HANDLE;
        }
        if (nr->netColour.handle)
            nr->ctx.destroy(nr->netColour);
        if (nr->netRef.handle)
            nr->ctx.destroy(nr->netRef);
        if (nr->netDepth.handle)
            nr->ctx.destroy(nr->netDepth);
        if (nr->netMotion.handle)
            nr->ctx.destroy(nr->netMotion);
        for (int i = 0; i < 3; ++i)
            if (nr->fences[i]) {
                vkDestroyFence(nr->ctx.device, nr->fences[i], nullptr);
                nr->fences[i] = VK_NULL_HANDLE;
            }
        if (nr->pool) {
            vkDestroyCommandPool(nr->ctx.device, nr->pool, nullptr);
            nr->pool = VK_NULL_HANDLE;
        }
        if (nr->timeline) {
            vkDestroySemaphore(nr->ctx.device, nr->timeline, nullptr);
            nr->timeline = VK_NULL_HANDLE;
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

void worker_main(AcuNr* nr) {
    try {
        const std::vector<VulkanGpu> gpus = list_vulkan_gpus();
        nr->ctx.want_luid = true;
        choose_vulkan_luid(nr, gpus);
        nr->ctx.timeline_semaphore = true;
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
        nr::HostDevice host;
        host.instance = nr->ctx.instance;
        host.physical = nr->ctx.physical;
        host.device = nr->ctx.device;
        host.queue = nr->ctx.queue;
        host.queue_family = nr->ctx.family;
        std::string root = to_utf8(nr->root);
        nr::RuntimeConfig config;
        config.root = root;
        config.width = nr->netW;
        config.height = nr->netH;
        config.colour_format = kColourFormat;
        config.motion_point = true;
        config.reuse = nr->reuseEvery >= 2;
        nr::TemporalConfig temporal;
        temporal.enable = true;
        temporal.shaders = root + "/dlssnr-amd/shaders/temporal";
        nr->runtime = std::make_unique<nr::Runtime>(host, config, nr::ControlMaskConfig{}, temporal);
        if (nr->scaled)
            build_scaled(nr);
        warm_up(nr);
        build_ring(nr);
        nr->warmupSecs = secs_since(nr->start);
        append_log(nr->logPath, "lista (warm-up " + std::to_string(nr->warmupSecs) + " s)");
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
    if (!queue || !config || config->size != sizeof(AcuNrConfig) || !config->root || !config->colour ||
        !config->depth || !config->motion || !config->width || !config->height)
        return nullptr;
    std::unique_ptr<AcuNr> nr(new AcuNr());
    nr->root = config->root;
    if (config->logPath)
        nr->logPath = config->logPath;
    nr->width = config->width;
    nr->height = config->height;
    nr->reuseEvery = config->reuseEvery;
    NetSize picked = pick_network_size(config->width, config->height, config->networkWidth, config->networkHeight);
    nr->netW = picked.w;
    nr->netH = picked.h;
    nr->scaled = nr->netW != nr->width || nr->netH != nr->height;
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
    float ms = nr->runtime ? nr->runtime->average_gpu_ms() : 0.0f;
    char b[96]{};
    std::snprintf(b, sizeof b, "activa a %ux%u, GPU %.1f ms", nr->netW, nr->netH, double(ms));
    nr->statusText = b;
    if (nr->reuseEvery >= 2)
        nr->statusText += " (reuso cada " + std::to_string(nr->reuseEvery) + ")";
    return nr->statusText.c_str();
}

int acu_nr_run(AcuNr* nr, const AcuNrFrame* frame) {
    if (!nr || !frame || frame->size != sizeof(AcuNrFrame))
        return 0;
    if (nr->state.load() != ACU_NR_READY)
        return 0;
    uint64_t slot = nr->frames % 3;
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
    ownership(cmd, imgs, nr->ctx.family, true);
    try {
        if (nr->scaled)
            record_scaled_frame(nr, cmd, frame);
        else
            record_direct_frame(nr, cmd, frame);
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
    VkTimelineSemaphoreSubmitInfo ts{VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO};
    ts.waitSemaphoreValueCount = 1;
    ts.pWaitSemaphoreValues = &ready;
    ts.signalSemaphoreValueCount = 1;
    ts.pSignalSemaphoreValues = &done;
    VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.pNext = &ts;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &nr->timeline;
    si.pWaitDstStageMask = &stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &nr->timeline;
    if (vkQueueSubmit(nr->ctx.queue, 1, &si, fence) != VK_SUCCESS) {
        if (SUCCEEDED(nr->queue->Signal(nr->fence, done)))
            nr->queue->Wait(nr->fence, done);
        fail_nr(nr, "vkQueueSubmit failed");
        return 0;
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
    ++nr->frames;
    if (nr->frames % 600 == 0) {
        float ms = nr->runtime->average_gpu_ms();
        char b[64]{};
        std::snprintf(b, sizeof b, "runs=%llu avg GPU %.1f ms", (unsigned long long)nr->frames, double(ms));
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

