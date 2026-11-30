// Builds one compute pipeline from a NRVK_PIPE_DUMP line, the way nrvk::Kernel::make_pipeline does.
// Exit 0 + "OK": the driver's compiler (LLPC on Windows) built it. A crash or an exit is the answer too:
// survey_llpc.py runs one process per pipeline.
#include "nrvk.hpp"

#include <cstdio>
#include <cstdlib>
#include <sstream>

static std::vector<std::string> split(const std::string& s, char sep) {
    std::vector<std::string> out;
    std::stringstream ss(s);
    for (std::string part; std::getline(ss, part, sep);) out.push_back(part);
    return out;
}

static std::vector<VkDescriptorSetLayoutBinding> bindings(const std::vector<std::string>& fields) {
    std::vector<VkDescriptorSetLayoutBinding> lb;
    for (size_t i = 3; i < fields.size(); ++i) {
        unsigned b = 0, t = 0, c = 0;
        std::sscanf(fields[i].c_str(), "%u:%u:%u", &b, &t, &c);
        lb.push_back({b, VkDescriptorType(t), c, VK_SHADER_STAGE_COMPUTE_BIT, nullptr});
    }
    return lb;
}

static void print_statistic(const VkPipelineExecutableStatisticKHR& s) {
    std::printf(" %s=", s.name);
    switch (s.format) {
    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_BOOL32_KHR: std::printf("%u", s.value.b32); break;
    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: std::printf("%lld", (long long)s.value.i64); break;
    case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: std::printf("%llu", (unsigned long long)s.value.u64); break;
    default: std::printf("%g", s.value.f64); break;
    }
}

static void print_statistics(VkDevice device, VkPipeline pipeline) {
    auto get = reinterpret_cast<PFN_vkGetPipelineExecutableStatisticsKHR>(
        vkGetDeviceProcAddr(device, "vkGetPipelineExecutableStatisticsKHR"));
    if (!get) return;
    VkPipelineExecutableInfoKHR info{VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR};
    info.pipeline = pipeline; info.executableIndex = 0;
    uint32_t n = 0;
    get(device, &info, &n, nullptr);
    std::vector<VkPipelineExecutableStatisticKHR> s(n, {VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR});
    get(device, &info, &n, s.data());
    for (const auto& x : s) print_statistic(x);
}

int main(int argc, char** argv) {
    if (argc != 2) {
        std::fprintf(stderr, "usage: pipe_probe \"<NRVK_PIPE_DUMP line>\"\n");
        return 2;
    }
    const auto f = split(argv[1], '|');
    const uint32_t push_bytes = uint32_t(std::strtoul(f.at(1).c_str(), nullptr, 10));
    const auto lb = bindings(f);
    nrvk::Context ctx;
    ctx.create();
    VkDevice device = ctx.device;

    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = uint32_t(lb.size()); li.pBindings = lb.data();
    VkDescriptorSetLayout dsl{};
    NRVK_CHECK(vkCreateDescriptorSetLayout(device, &li, nullptr, &dsl));
    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, push_bytes};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1; pli.pSetLayouts = &dsl;
    pli.pushConstantRangeCount = push_bytes ? 1 : 0; pli.pPushConstantRanges = &pcr;
    VkPipelineLayout layout{};
    NRVK_CHECK(vkCreatePipelineLayout(device, &pli, nullptr, &layout));

    const std::vector<uint32_t> code = nrvk::read_spirv(f.at(0));
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = code.size() * 4; smi.pCode = code.data();
    VkShaderModule module{};
    NRVK_CHECK(vkCreateShaderModule(device, &smi, nullptr, &module));

    VkPipelineShaderStageRequiredSubgroupSizeCreateInfo req{
        VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_REQUIRED_SUBGROUP_SIZE_CREATE_INFO};
    req.requiredSubgroupSize = 32;
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
    cpi.stage.pNext = &req;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = module; cpi.stage.pName = "main";
    cpi.layout = layout;
    VkPipelineRobustnessCreateInfoEXT robustness{VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT};
    robustness.storageBuffers = robustness.uniformBuffers = robustness.vertexInputs =
        VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT;
    robustness.images = VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DISABLED_EXT;
    if (ctx.pipeline_robustness && !std::getenv("PROBE_NO_ROBUSTNESS")) cpi.pNext = &robustness;
    const bool stats = std::getenv("NRVK_EXEC_STATS") != nullptr;
    if (stats) cpi.flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;
    VkPipeline pipeline{};
    const VkResult r = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipeline);
    std::printf("%s %d", r == VK_SUCCESS ? "OK" : "VKFAIL", int(r));
    if (r == VK_SUCCESS && stats) print_statistics(device, pipeline);
    std::printf("\n");
    return r == VK_SUCCESS ? 0 : 3;
}
