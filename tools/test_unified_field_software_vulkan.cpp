/*
Optional software execution test for Unified Field HLSL, not a renderer.
The device is required to be a Vulkan CPU device (for example Mesa Lavapipe).
It tests real buffer-backed SPIR-V dispatches; it does not test DirectX 12,
hardware-GPU performance, or the engine's render graph. Buffer-fed volume
results are compared against the C++ Beer–Lambert and HG reference. Prefix
scans and compaction really execute: the host reads totals to configure the
next fixture dispatch and independently verifies every exclusive offset.

Linux prerequisites: Vulkan 1.2 CPU ICD + loader, Vulkan headers, Microsoft
DXC with SPIR-V support, Python 3 and a C++17 compiler. The commands below
are run from the repository root (Bash). DXC and VULKAN_INCLUDE are optional
absolute-path overrides; configure VK_DRIVER_FILES if selecting an ICD.

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
hlsl="$root/shader/hlsl"
PYTHONPATH="$root/tools" PYTHONDONTWRITEBYTECODE=1 python3 -c \
  'from test_unified_field_hlsl import DYNAMIC; print(DYNAMIC)' > eval.hlsl
args=(-spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -T cs_6_0 -O3 -WX -Ges)
"$compiler" "${args[@]}" -fvk-u-shift 4 0 -E EvaluateMain -I "$hlsl" eval.hlsl -Fo eval.spv
"$compiler" "${args[@]}" -Gis -fvk-u-shift 4 0 -E EvaluateVolume -I "$hlsl" \
  "$root/tools/unified_field_volume_software_test.hlsl" -Fo volume.spv
"$compiler" "${args[@]}" -Gis -fvk-u-shift 4 0 -E EvaluateAmbient -I "$hlsl" \
  "$root/tools/unified_field_ao_software_test.hlsl" -Fo ambient.spv
"$compiler" "${args[@]}" -Gis -fvk-u-shift 4 0 -E EvaluateGBuffer -I "$hlsl" \
  "$root/tools/unified_field_gbuffer_software_test.hlsl" -Fo field_gbuffer.spv
"$compiler" "${args[@]}" -Gis -fvk-u-shift 4 0 -E EvaluateSphere -I "$hlsl" \
  "$root/tools/unified_field_sphere_software_test.hlsl" -Fo field_sphere.spv
"$compiler" "${args[@]}" -fvk-u-shift 2 0 -E main "$hlsl/UnifiedFieldMeshClassifyCS.hlsl" -Fo classify.spv
"$compiler" "${args[@]}" -fvk-u-shift 4 0 -E ValidateReservations "$hlsl/UnifiedFieldMeshEmitCS.hlsl" -Fo validate.spv
"$compiler" "${args[@]}" -fvk-u-shift 4 0 -E ValidateReservations -D UNIFIED_FIELD_MESH_VALIDATE_WAVE_OPS=1 \
  "$hlsl/UnifiedFieldMeshEmitCS.hlsl" -Fo validate_wave.spv
"$compiler" "${args[@]}" -fvk-u-shift 4 0 -E EmitMesh "$hlsl/UnifiedFieldMeshEmitCS.hlsl" -Fo emit.spv
scan="$hlsl/UnifiedFieldMeshScanCS.hlsl"
"$compiler" "${args[@]}" -fvk-u-shift 2 0 -E ScanCells "$scan" -Fo scan_cells.spv
"$compiler" "${args[@]}" -fvk-u-shift 2 0 -E ScanBlockSums "$scan" -Fo scan_blocks.spv
"$compiler" "${args[@]}" -fvk-u-shift 2 0 -E ScatterOffsets "$scan" -Fo scan_scatter.spv
compact="$hlsl/UnifiedFieldMeshCompactCS.hlsl"
"$compiler" "${args[@]}" -fvk-u-shift 5 0 -E ValidateCompaction "$compact" -Fo validate_compact.spv
"$compiler" "${args[@]}" -fvk-u-shift 5 0 -E CompactMesh "$compact" -Fo compact.spv
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -pedantic -O2 -I "$headers" -I "$root/source" \
  "$root/tools/test_unified_field_software_vulkan.cpp" -l:libvulkan.so.1 -o test
./test
*/
#include <vulkan/vulkan.h>
#include "rendering/field/fieldcore.h"
#include "rendering/field/fieldlighting.h"
#include "rendering/field/fieldmeshreadback.h"
#include "rendering/field/fieldshapes.h"
#include "rendering/field/fieldsurface.h"
#include "rendering/field/volumeoptics.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
#include <utility>

void Require(bool ok, std::string what) {
    if (!ok)
        throw std::runtime_error(what);
}
void Vk(VkResult x, const char* what) {
    Require(x == VK_SUCCESS, std::string(what) + " (" + std::to_string(x) + ")");
}
#define CALL(call) Vk(call, #call)
template<typename T> T Struct(VkStructureType type) {
    T result{};
    result.sType = type;
    return result;
}

struct Buffer {
    VkDevice device{};
    VkBuffer handle{};
    VkDeviceMemory memory{};
    VkDeviceSize size{};
    void* data{};
    Buffer() = default;
    Buffer(const Buffer&) = delete;
    Buffer& operator=(const Buffer&) = delete;
    ~Buffer() {
        if (data) vkUnmapMemory(device, memory);
        if (handle) vkDestroyBuffer(device, handle, nullptr);
        if (memory) vkFreeMemory(device, memory, nullptr);
    }
    template<typename T> T* As() { return static_cast<T*>(data); }
};

class Harness {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool commands{};
    VkCommandBuffer command{};
    VkDescriptorSetLayout layout{};
    VkPipelineLayout pipelineLayout{};
    VkDescriptorPool descriptorPool{};
    VkDescriptorSet descriptorSet{};
    VkPhysicalDeviceMemoryProperties memory{};
    std::vector<VkPipeline> pipelines;
    bool waveOperations{};

public:
    ~Harness() {
        for (const auto p : pipelines) vkDestroyPipeline(device, p, nullptr);
        if (commands) vkDestroyCommandPool(device, commands, nullptr);
        if (descriptorPool) vkDestroyDescriptorPool(device, descriptorPool, nullptr);
        if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
        if (layout) vkDestroyDescriptorSetLayout(device, layout, nullptr);
        if (device) vkDestroyDevice(device, nullptr);
        if (instance) vkDestroyInstance(instance, nullptr);
    }
    void Init() {
        auto app = Struct<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
        app.pApplicationName = "Unified Field software Vulkan verification";
        app.apiVersion = VK_API_VERSION_1_2;
        auto i = Struct<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
        i.pApplicationInfo = &app;
        CALL(vkCreateInstance(&i, nullptr, &instance));
        uint32_t n{};
        CALL(vkEnumeratePhysicalDevices(instance, &n, nullptr));
        std::vector<VkPhysicalDevice> devices(n);
        CALL(vkEnumeratePhysicalDevices(instance, &n, devices.data()));
        uint32_t family{};
        for (const auto p : devices) {
            VkPhysicalDeviceProperties prop{};
            vkGetPhysicalDeviceProperties(p, &prop);
            if (prop.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU || prop.apiVersion < VK_API_VERSION_1_2)
                continue;
            uint32_t count{};
            vkGetPhysicalDeviceQueueFamilyProperties(p, &count, nullptr);
            std::vector<VkQueueFamilyProperties> families(count);
            vkGetPhysicalDeviceQueueFamilyProperties(p, &count, families.data());
            for (uint32_t f = 0; f < count; ++f) {
                if ((families[f].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0) continue;
                physical = p;
                family = f;
                std::printf("Software Vulkan device: %s, API %u.%u.%u\n", prop.deviceName,
                            VK_API_VERSION_MAJOR(prop.apiVersion), VK_API_VERSION_MINOR(prop.apiVersion),
                            VK_API_VERSION_PATCH(prop.apiVersion));
                break;
            }
            if (physical) break;
        }
        Require(physical != VK_NULL_HANDLE, "No Vulkan 1.2 CPU compute device; hardware is not allowed");
        auto subgroup = Struct<VkPhysicalDeviceSubgroupProperties>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES);
        auto properties = Struct<VkPhysicalDeviceProperties2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2);
        properties.pNext = &subgroup;
        vkGetPhysicalDeviceProperties2(physical, &properties);
        const VkSubgroupFeatureFlags required = VK_SUBGROUP_FEATURE_BASIC_BIT | VK_SUBGROUP_FEATURE_ARITHMETIC_BIT |
                                                VK_SUBGROUP_FEATURE_BALLOT_BIT;
        waveOperations = (subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) != 0 &&
                         (subgroup.supportedOperations & required) == required;
        auto scalar = Struct<VkPhysicalDeviceScalarBlockLayoutFeatures>(
            VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES);
        auto features = Struct<VkPhysicalDeviceFeatures2>(VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2);
        features.pNext = &scalar;
        vkGetPhysicalDeviceFeatures2(physical, &features);
        Require(scalar.scalarBlockLayout == VK_TRUE, "scalarBlockLayout required for 20-byte HLSL queries");
        const float priority = 1;
        auto q = Struct<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
        q.queueFamilyIndex = family;
        q.queueCount = 1;
        q.pQueuePriorities = &priority;
        auto d = Struct<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
        d.queueCreateInfoCount = 1;
        d.pQueueCreateInfos = &q;
        d.pNext = &scalar;
        CALL(vkCreateDevice(physical, &d, nullptr, &device));
        vkGetDeviceQueue(device, family, 0, &queue);
        vkGetPhysicalDeviceMemoryProperties(physical, &memory);

        auto cp = Struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
        cp.queueFamilyIndex = family;
        cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        CALL(vkCreateCommandPool(device, &cp, nullptr, &commands));
        auto ca = Struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
        ca.commandPool = commands;
        ca.commandBufferCount = 1;
        ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        CALL(vkAllocateCommandBuffers(device, &ca, &command));

        std::array<VkDescriptorSetLayoutBinding, 7> bindings{};
        for (uint32_t b = 0; b < bindings.size(); ++b)
            bindings[b] = {b, Kind(b), 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        auto li = Struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
        li.bindingCount = bindings.size();
        li.pBindings = bindings.data();
        CALL(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout));
        auto lp = Struct<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
        lp.setLayoutCount = 1;
        lp.pSetLayouts = &layout;
        CALL(vkCreatePipelineLayout(device, &lp, nullptr, &pipelineLayout));
        const VkDescriptorPoolSize sizes[] = {{Kind(0), 1}, {Kind(1), 6}};
        auto dp = Struct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
        dp.maxSets = 1;
        dp.poolSizeCount = 2;
        dp.pPoolSizes = sizes;
        CALL(vkCreateDescriptorPool(device, &dp, nullptr, &descriptorPool));
        auto da = Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
        da.descriptorPool = descriptorPool;
        da.descriptorSetCount = 1;
        da.pSetLayouts = &layout;
        CALL(vkAllocateDescriptorSets(device, &da, &descriptorSet));
    }
    bool HasWaveOperations() const { return waveOperations; }
    static VkDescriptorType Kind(uint32_t binding) {
        return binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    }
    void Alloc(Buffer& b, VkDeviceSize size) {
        b.device = device;
        b.size = size;
        auto desc = Struct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
        desc.size = size;
        desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        desc.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        CALL(vkCreateBuffer(device, &desc, nullptr, &b.handle));
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements(device, b.handle, &req);
        auto ai = Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
        ai.allocationSize = req.size;
        const VkMemoryPropertyFlags needed = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (; ai.memoryTypeIndex < memory.memoryTypeCount; ++ai.memoryTypeIndex) {
            if ((req.memoryTypeBits & (1u << ai.memoryTypeIndex)) &&
                (memory.memoryTypes[ai.memoryTypeIndex].propertyFlags & needed) == needed)
                break;
        }
        Require(ai.memoryTypeIndex < memory.memoryTypeCount, "No coherent host-visible memory");
        CALL(vkAllocateMemory(device, &ai, nullptr, &b.memory));
        CALL(vkBindBufferMemory(device, b.handle, b.memory, 0));
        CALL(vkMapMemory(device, b.memory, 0, size, 0, &b.data));
        Fill(b, 0);
    }
    static void Fill(Buffer& b, int byte) { std::memset(b.data, byte, b.size); }
    void Bind(uint32_t binding, Buffer& b, VkDeviceSize range = VK_WHOLE_SIZE) {
        auto info = VkDescriptorBufferInfo{b.handle, 0, range};
        auto update = Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
        update.dstSet = descriptorSet;
        update.dstBinding = binding;
        update.descriptorCount = 1;
        update.descriptorType = Kind(binding);
        update.pBufferInfo = &info;
        vkUpdateDescriptorSets(device, 1, &update, 0, nullptr);
    }
    VkPipeline Compile(const char* file, const char* entry) {
        std::ifstream input(file, std::ios::binary | std::ios::ate);
        const std::streamoff size = input.tellg();
        Require(input.good() && size > 0 && size % 4 == 0, file);
        std::vector<uint32_t> words(static_cast<size_t>(size) / 4);
        input.seekg(0);
        Require(bool(input.read(reinterpret_cast<char*>(words.data()), size)), file);
        auto module = Struct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
        module.codeSize = static_cast<size_t>(size);
        module.pCode = words.data();
        VkShaderModule sm{};
        CALL(vkCreateShaderModule(device, &module, nullptr, &sm));
        auto desc = Struct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
        desc.layout = pipelineLayout;
        desc.stage = Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
        desc.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        desc.stage.module = sm;
        desc.stage.pName = entry;
        VkPipeline pipeline{};
        const auto status = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &desc, nullptr, &pipeline);
        vkDestroyShaderModule(device, sm, nullptr);
        Vk(status, file);
        pipelines.push_back(pipeline);
        return pipeline;
    }
    void Dispatch(std::initializer_list<std::pair<VkPipeline, uint32_t>> passes) {
        CALL(vkResetCommandBuffer(command, 0));
        auto begin = Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
        begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        CALL(vkBeginCommandBuffer(command, &begin));
        vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptorSet, 0, nullptr);
        auto barrier = Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        bool first = true;
        for (const auto& [pipeline, groups] : passes) {
            if (!first) vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
            first = false;
            vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdDispatch(command, groups, 1, 1);
        }
        // Make writes visible both to the CPU readback and to a later
        // compute submission (classification is consumed by validation).
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             VK_PIPELINE_STAGE_HOST_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &barrier, 0, nullptr, 0, nullptr);
        CALL(vkEndCommandBuffer(command));
        auto submit = Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
        submit.commandBufferCount = 1;
        submit.pCommandBuffers = &command;
        CALL(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
        CALL(vkQueueWaitIdle(queue));
    }
};

using V3 = UnifiedField::Vec3;
using F4 = std::array<float, 4>;
using U4 = std::array<uint32_t, 4>;
struct Node { F4 a, b; U4 meta; };
struct Query { float pos[3]; uint32_t first, count; };
struct Result { float value; uint32_t material, kind, quality; };
static_assert(sizeof(Node) == 48 && sizeof(Query) == 20 && sizeof(Result) == 16);

void Evaluate(Harness& h) {
    using namespace UnifiedField;
    using namespace UnifiedField::Shapes;
    const std::vector<Node> data{
        {{2, 0, 0, 1}, {}, {0, 10, 0, 0}},     // 0: sphere
        {{0, 0, 0, .5}, {1,2,1,0}, {2, 11, 0, 0}}, // 1: rounded box
        {{}, {}, {6, 0, 0, 1}},                  // 2: union
        {{0, 0, 0, 3}, {}, {0, 12, 0, 0}},       // 3: sphere shell
        {{0, 0, 0, 1}, {}, {0, 13, 0, 0}},       // 4: hole
        {{}, {}, {7, 0, 0, 1}},                  // 5: difference, local indices
        {{0, -1, 0, .75}, {0,1,0,0}, {3, 14, 0, 0}}, // 6: capsule
        {{0,4,0,0}, {0,1e20f,0,0}, {4,15,0,0}},  // 7: plane
        {{0,0,0,.75}, {1.5f,0,0,0}, {5,16,0,0}}, // 8: gyroid (not distance)
        {{}, {}, {7, 0, 0, 1}},                  // 9: invalid forward reference alone
        {{}, {}, {255, 0, 0, 0}},                // 10: invalid opcode
        {{0,0,0,-1}, {}, {0,17,0,0}},            // 11: invalid shape parameter
    };
    const std::pair<uint32_t,uint32_t> programs[]{
        {0,1}, {1,1}, {0,3}, {3,3}, {6,1}, {7,1}, {8,1},
        {9,1}, {10,1}, {11,1}, {12,1}, {0,0}, {0,33}, {11,2}, {0xffffffffu,2}
    };
    std::vector<Query> queries;
    std::vector<Sample> reference;
    for (uint32_t i = 0; i < 257; ++i) {
        auto [first, count] = programs[i % std::size(programs)];
        const Query query{{(int((i * 17) % 49) - 24) * .17f,
                           (int((i * 23) % 43) - 21) * .21f,
                           (int((i * 29) % 41) - 20) * .085f}, first, count};
        queries.push_back(query);
        const V3 p{query.pos[0], query.pos[1], query.pos[2]};
        Sample expected;
        switch (i % std::size(programs)) {
        case 0: expected = Sphere(p, {2,0,0},1,10); break;
        case 1: expected = RoundedBox(p,{}, {1,2,1}, .5, 11); break;
        case 2: expected = Union(Sphere(p,{2,0,0},1,10), RoundedBox(p,{}, {1,2,1}, .5,11)); break;
        case 3: expected = Difference(Sphere(p,{},3,12), Sphere(p,{},1,13)); break;
        case 4: expected = Capsule(p,{0,-1,0}, {0,1,0},.75,14); break;
        case 5: expected = Plane(p,{0,4,0},{0,1e20,0},15); break;
        case 6: expected = Gyroid(p, {}, .75,1.5,16); break;
        }
        reference.push_back(expected);
    }
    queries.push_back(Query{{std::numeric_limits<float>::infinity(), 0, 0}, 0, 1});
    reference.push_back(Sample{});
    Buffer params, nodes, points, results;
    h.Alloc(params, 16);
    h.Alloc(nodes, data.size() * sizeof(Node));
    h.Alloc(points, queries.size() * sizeof(Query));
    h.Alloc(results, (reference.size() + 3u) * sizeof(Result));
    *params.As<uint32_t>() = static_cast<uint32_t>(queries.size());
    std::memcpy(nodes.data, data.data(), nodes.size);
    std::memcpy(points.data, queries.data(), points.size);
    Harness::Fill(results, 0xcc);
    h.Bind(0, params); h.Bind(1, nodes); h.Bind(2, points); h.Bind(4, results);
    const auto pipeline = h.Compile("eval.spv", "EvaluateMain");
    h.Dispatch({{pipeline, 6}});
    unsigned invalid = 0;
    double maxError = 0;
    for (size_t i = 0; i < reference.size(); ++i) {
        const Sample expected = reference[i];
        const Result result = results.As<Result>()[i];
        const bool valid = expected.IsValid();
        if (!valid) ++invalid;
        Require(std::isfinite(result.value) && result.material == (valid ? expected.material : 0u) &&
                result.kind == (valid ? static_cast<uint32_t>(expected.kind) : 0xffffffffu) &&
                result.quality == (valid ? static_cast<uint32_t>(expected.quality) : 0u),
                "Evaluator metadata at query " + std::to_string(i));
        const double error = std::fabs(result.value - (valid ? expected.value : 0.0));
        maxError = std::max(maxError, error);
        Require(error <= 4e-6, "Evaluator numeric error at query " + std::to_string(i) + ": " + std::to_string(error));
    }
    uint32_t sentinel[12];
    std::memset(sentinel, 0xcc, sizeof(sentinel));
    Require(std::memcmp(results.As<Result>() + reference.size(), sentinel, sizeof(sentinel)) == 0, "evaluator overshot result bound");
    std::printf("Runtime evaluator readback: %zu queries (%u invalid correctly rejected), max value error %.9g, output tail untouched\n",
                reference.size(), invalid, maxError);
}

using Work = std::array<uint32_t, 2>;
using Triangle = std::array<F4, 3>;
static_assert(sizeof(Work) == 8 && sizeof(Triangle) == 48);

bool Tail(const Buffer& b, VkDeviceSize byteOffset) {
    const auto* bytes = static_cast<const unsigned char*>(b.data);
    return std::all_of(bytes + byteOffset, bytes + b.size, [](unsigned char c) { return c == 0xcc; });
}
using ScanStatus = std::array<uint32_t, 5>;

class UniformScan
{
    Harness& h;
    const VkPipeline cellsPipeline, blocksPipeline, scatterPipeline;

public:
    static constexpr uint32_t BlockSize = 256;
    static constexpr uint32_t MaxCells = 64u*64u*64u;
    enum class Short { None, WorkView, LocalView, SumsView, BasesView, OutputView, StatusView };
    struct Phases { uint32_t cells, blocks, scatter; };

    explicit UniformScan(Harness& harness)
        : h(harness), cellsPipeline(h.Compile("scan_cells.spv", "ScanCells")),
          blocksPipeline(h.Compile("scan_blocks.spv", "ScanBlockSums")),
          scatterPipeline(h.Compile("scan_scatter.spv", "ScatterOffsets")) {}
    static uint32_t Tiles(uint32_t cells) { return (cells+BlockSize-1)/BlockSize; }
    static bool Ready(const ScanStatus& status, uint32_t cells, uint32_t limit) {
        if (cells == 0u || cells > MaxCells || limit > 12u*MaxCells)
            return false;
        const auto tiles = Tiles(cells);
        return status[0]==0 && status[1]==tiles && status[2]<=std::min(limit,12u*cells) &&
               status[3]==1 && status[4]==tiles;
    }
    ScanStatus Run(Buffer& work, Buffer& offsets, uint32_t cells, uint32_t limit, Phases phases,
                   Short shortView = Short::None)
    {
        Buffer params, local, sums, bases, status;
        const auto available = static_cast<uint32_t>(work.size / sizeof(Work));
        const auto scratchCells = std::min(available, MaxCells);
        h.Alloc(params, sizeof(U4)); *params.As<U4>() = {cells,limit,0,0};
        h.Alloc(local, scratchCells*sizeof(uint32_t));
        h.Alloc(sums, Tiles(scratchCells)*sizeof(uint32_t));
        h.Alloc(bases, Tiles(scratchCells)*sizeof(uint32_t));
        h.Alloc(status, sizeof(ScanStatus));
        // Do not rely on a cleared scratch buffer or stale scan records.
        Harness::Fill(local, 0xcc); Harness::Fill(sums, 0xcc); Harness::Fill(bases, 0xcc);
        Harness::Fill(offsets, 0xcc);
        h.Bind(0,params);
        h.Bind(1,work,shortView==Short::WorkView ? (cells-1)*sizeof(Work) : VK_WHOLE_SIZE);
        h.Bind(2,local,shortView==Short::LocalView ? (cells-1)*sizeof(uint32_t) : VK_WHOLE_SIZE);
        h.Bind(3,sums,shortView==Short::SumsView ? (Tiles(cells)-1)*sizeof(uint32_t) : VK_WHOLE_SIZE);
        h.Bind(4,bases,shortView==Short::BasesView ? (Tiles(cells)-1)*sizeof(uint32_t) : VK_WHOLE_SIZE);
        h.Bind(5,offsets,shortView==Short::OutputView ? (cells-1)*sizeof(uint32_t) : VK_WHOLE_SIZE);
        h.Bind(6,status,shortView==Short::StatusView ? sizeof(ScanStatus)-sizeof(uint32_t) : VK_WHOLE_SIZE);
        h.Dispatch({{cellsPipeline, phases.cells}, {blocksPipeline, phases.blocks}, {scatterPipeline, phases.scatter}});
        return *status.As<ScanStatus>();
    }
    uint32_t Scan(Buffer& work, Buffer& offsets, uint32_t cells, uint32_t limit) {
        const auto blocks = Tiles(cells);
        const auto status = Run(work, offsets, cells, limit, {blocks+1, 2, blocks+1});
        Require(Ready(status,cells,limit), "Scan did not publish its exclusive prefix and total");
        Require(Tail(offsets,cells*sizeof(uint32_t)), "Scan wrote the output padding");
        return status[2];
    }
};

void VerifyUniformScan(Harness& h, UniformScan& scan)
{
    const uint32_t lengths[]{1,2,255,256,257,511,512,513,4097,65535,65536,65537,262143,262144};
    uint64_t compared = 0;
    for (const auto cells : lengths)
    {
        Buffer work, offsets;
        h.Alloc(work, cells*sizeof(Work)); h.Alloc(offsets,(cells+3)*sizeof(uint32_t));
        uint32_t expected = 0;
        for (uint32_t i=0; i<cells; ++i)
        {
            const auto count = cells == 1 ? 0 : cells == 262144 ? 12 : ((i*9u)^(i>>4))%13;
            work.As<Work>()[i] = {count,0};
            expected += count;
        }
        Require(scan.Scan(work,offsets,cells,expected)==expected, "Scan runtime total differs from serial reference");
        uint32_t prefix = 0;
        for (uint32_t i=0; i<cells; ++i) {
            Require(offsets.As<uint32_t>()[i] == prefix, "Scan failed to produce an exclusive, stable offset");
            prefix += work.As<Work>()[i][0];
        }
        compared += cells;
    }
    constexpr uint32_t cells = 513;
    constexpr uint32_t total = 6*cells;
    Buffer work, offsets;
    h.Alloc(work,cells*sizeof(Work)); h.Alloc(offsets,(cells+3)*sizeof(uint32_t));
    std::fill_n(work.As<Work>(), cells, Work{6,0});
    uint32_t guards = 0;
    auto reject = [&](uint32_t count, uint32_t limit, UniformScan::Phases phases, uint32_t flags,
                      UniformScan::Short view = UniformScan::Short::None) {
        const auto status = scan.Run(work,offsets,count,limit,phases,view);
        Require(status[0]==flags && status[3]==0 && status[4]==0 && Tail(offsets,0),
                "Rejected scan touched final output or lost its diagnostic");
        ++guards;
    };
    constexpr UniformScan::Phases full{3,1,3};
    reject(cells,total,{0,1,3},8);                     // stale scratch, no first pass
    reject(cells,total,{2,1,3},8);                     // partial first pass
    reject(cells,total,{3,0,3},0);                     // no global approval
    reject(cells,total-1,full,16);                     // exceeds caller budget
    reject(0,total,full,2);
    reject(UniformScan::MaxCells+1,total,full,2);
    reject(cells,0xffffffffu,full,2);
    work.As<Work>()[511][1]=32; reject(cells,total,full,32); work.As<Work>()[511][1]=0;
    work.As<Work>()[512][0]=13; reject(cells,total,full,4); work.As<Work>()[512][0]=6;
    work.As<Work>()[12][0]=0xffffffffu; reject(cells,total,full,4); work.As<Work>()[12][0]=6;
    for (auto shortView : {UniformScan::Short::WorkView, UniformScan::Short::LocalView,
                           UniformScan::Short::SumsView, UniformScan::Short::BasesView, UniformScan::Short::OutputView})
        reject(cells,total,full,2,shortView);
    reject(cells,total,full,0,UniformScan::Short::StatusView);

    const auto partial = scan.Run(work, offsets, cells, total, {3,1,2});
    Require(partial==ScanStatus{0,3,total,1,2} && !UniformScan::Ready(partial,cells,total),
            "Incomplete scatter was publishable");
    Require(offsets.As<uint32_t>()[511] == 511*6 && Tail(offsets,512*sizeof(uint32_t)),
            "Partial scatter touched lanes beyond its dispatched blocks");
    const auto complete = scan.Scan(work,offsets,cells,total);
    Require(complete==total, "Fresh full scan did not replace the partial private result");
    std::printf("Runtime exclusive scan: %zu sizes / %llu offsets, max total %u; "
                "%u rejected inputs kept offsets untouched and incomplete scatter was unpublishable\n",
                std::size(lengths), static_cast<unsigned long long>(compared), 12u*UniformScan::MaxCells,guards);
}

template<class VerifyIndexed>
void Compact(Harness& h, UniformScan& scan, uint32_t cells, uint32_t reserved, Buffer& actual,
             Buffer& candidateOffsets, Buffer& source, const VerifyIndexed& verifyIndexed) {
    Buffer params, actualOffsets, packed, status;
    h.Alloc(params, sizeof(U4));
    h.Alloc(actualOffsets, cells * sizeof(uint32_t));
    h.Alloc(status, sizeof(U4) + sizeof(uint32_t));
    std::vector<Triangle> expected;
    for (uint32_t i = 0; i < cells; ++i) {
        const auto start = candidateOffsets.As<uint32_t>()[i];
        for (uint32_t j = 0; j < actual.As<Work>()[i][0]; ++j)
            expected.push_back(source.As<Triangle>()[start+j]);
    }
    const auto total = scan.Scan(actual,actualOffsets,cells,reserved);
    Require(total == expected.size(), "Scan total differs from the number of actual faces");
    Require(total > 0 && total < reserved, "Compaction fixture must contain valid faces and holes");
    h.Alloc(packed, (total+3) * sizeof(Triangle));
    const U4 layout{cells,reserved,total,0};
    *params.As<U4>() = layout;
    h.Bind(0, params); h.Bind(1, actual); h.Bind(2, candidateOffsets);
    h.Bind(3, actualOffsets); h.Bind(4, source); h.Bind(5, packed); h.Bind(6, status,sizeof(U4));
    const auto validate = h.Compile("validate_compact.spv", "ValidateCompaction");
    const auto copy = h.Compile("compact.spv", "CompactMesh");
    const uint32_t groups = (cells + 63) / 64;
    const auto ready = [](U4 proof, uint32_t numCells, uint32_t numTriangles) {
        return proof == U4{0,numCells,numCells,numTriangles};
    };
    auto clear = [&] {
        Harness::Fill(packed, 0xcc);
        Harness::Fill(status, 0xcc);
        *status.As<U4>() = {};
    };
    auto run = [&](bool validateFirst, uint32_t validationGroups, uint32_t copyGroups) {
        clear();
        // The compute-to-compute barrier in Dispatch is part of the shader
        // contract; waiting/readback only happens after both passes finish.
        if (validateFirst)
            h.Dispatch({{validate,validationGroups}, {copy,copyGroups}});
        else
            h.Dispatch({{copy,copyGroups}});
        Require(Tail(status,sizeof(U4)), "Compaction changed status padding");
    };
    run(true, groups, groups+1);
    Require(ready(*status.As<U4>(),cells,total), "Validation alone did not prove completion of every packed write");
    Require(std::memcmp(packed.data, expected.data(), total * sizeof(Triangle)) == 0,
            "Compaction did not copy the stable, hole-free triangle sequence");
    Require(Tail(packed, total * sizeof(Triangle)), "Compaction changed geometry padding");
    verifyIndexed(packed.data,total);

    uint32_t rejected = 0;
    auto reject = [&](bool validateFirst, uint32_t validationGroups, uint32_t expectedFlags) {
        run(validateFirst, validationGroups, groups+1);
        Require(Tail(packed, 0), "Rejected compaction wrote packed triangles");
        const auto proof = *status.As<U4>();
        Require(proof[0] == expectedFlags && proof[1] < cells && proof[2] == 0 && proof[3] == 0,
                "Compaction rejected without expected status semantics");
        ++rejected;
    };
    reject(false, groups, 0);      // Status was cleared but never approved.
    reject(true, groups-1, 0);     // Flag-free but incomplete approval.
    constexpr uint32_t reservationError = 4, layoutError = 2;
    auto& badActualPrefix = actualOffsets.As<uint32_t>()[0];
    ++badActualPrefix; reject(true, groups, reservationError); --badActualPrefix;
    auto& misplacedBoundary = actualOffsets.As<uint32_t>()[cells/2];
    ++misplacedBoundary; reject(true, groups, reservationError); --misplacedBoundary;
    auto& badCandidatePrefix = candidateOffsets.As<uint32_t>()[1];
    const auto savedCandidate = badCandidatePrefix;
    badCandidatePrefix = reserved+1; reject(true, groups, reservationError); badCandidatePrefix = savedCandidate;
    auto& failedSource = actual.As<Work>()[0][1];
    failedSource = 1; reject(true, groups, reservationError | 1u); failedSource = 0;
    auto& actualCount = actual.As<Work>()[cells-1][0];
    ++actualCount; reject(true, groups, reservationError); --actualCount;

    params.As<U4>()->at(2) = total-1; reject(true, groups, reservationError); *params.As<U4>() = layout;
    h.Bind(5, packed, (total-1)*sizeof(Triangle)); reject(true, groups, layoutError); h.Bind(5,packed);
    h.Bind(4, source, (reserved-1)*sizeof(Triangle)); reject(true, groups, layoutError); h.Bind(4,source);
    h.Bind(3, actualOffsets, (cells-1)*sizeof(uint32_t)); reject(true, groups, layoutError); h.Bind(3,actualOffsets);
    h.Bind(2, candidateOffsets, (cells-1)*sizeof(uint32_t)); reject(true, groups, layoutError); h.Bind(2,candidateOffsets);
    h.Bind(1, actual, (cells-1)*sizeof(Work)); reject(true, groups, layoutError); h.Bind(1,actual);
    for (size_t shortStatus : {4u, 8u, 12u}) {
        h.Bind(6, status, shortStatus);
        reject(true, groups, 0);
    }
    h.Bind(6, status, sizeof(U4));
    params.As<U4>()->at(0) = 0; reject(true, groups, layoutError); *params.As<U4>() = layout;

    clear();
    h.Dispatch({{validate,groups}});
    Require(*status.As<U4>() == U4{0,cells,0,0}, "Validation modified write-completion coordinates");
    h.Bind(6,status,12);
    h.Dispatch({{copy,groups}});
    Require(*status.As<U4>() == U4{0,cells,0,0} && Tail(packed,0),
            "Copy with a truncated status view wrote after successful validation");
    h.Bind(6,status,sizeof(U4));

    uint32_t partialGroups = 1;
    for (; partialGroups<groups; ++partialGroups) {
        const auto prefixFaces = actualOffsets.As<uint32_t>()[partialGroups*64];
        if (prefixFaces > 0 && prefixFaces < total)
            break;
    }
    Require(partialGroups<groups, "Compaction fixture cannot exercise partial nonempty writes");
    const uint32_t partialCells = partialGroups*64;
    const uint32_t partialFaces = actualOffsets.As<uint32_t>()[partialCells];
    run(true,groups,partialGroups);
    Require(*status.As<U4>() == U4{0,cells,partialCells,partialFaces} &&
            !ready(*status.As<U4>(),cells,total), "A short copy with skipped faces was publishable");
    Require(std::memcmp(packed.data,expected.data(),partialFaces*sizeof(Triangle)) == 0 &&
            Tail(packed,partialFaces*sizeof(Triangle)), "Partial copy wrote outside its valid private prefix");

    // Skipping only zero-work cells leaves the entire packed array valid,
    // but still cannot prove full execution from a triangle count alone.
    const uint32_t suffixCells = (groups-1)*64;
    Require(actualOffsets.As<uint32_t>()[suffixCells] == total, "Expected zero-work final compaction cells");
    run(true,groups,groups-1);
    Require(*status.As<U4>() == U4{0,cells,suffixCells,total} && !ready(*status.As<U4>(),cells,total) &&
            std::memcmp(packed.data,expected.data(),total*sizeof(Triangle)) == 0 &&
            Tail(packed,total*sizeof(Triangle)), "Short copy of an empty tail became publishable");

    // A genuinely empty chunk is not an error if it has a valid descriptor
    // and nonzero cell count. It approves but publishes no geometry.
    std::vector<Work> savedActual(actual.As<Work>(), actual.As<Work>()+cells);
    std::fill_n(actual.As<Work>(), cells, Work{});
    std::fill_n(actualOffsets.As<uint32_t>(), cells, 0u);
    params.As<U4>()->at(2) = 0;
    run(true,groups,groups);
    Require(ready(*status.As<U4>(),cells,0) && Tail(packed,0), "Compaction rejected empty geometry");
    run(true,groups,groups-1);
    Require(*status.As<U4>() == U4{0,cells,suffixCells,0} && !ready(*status.As<U4>(),cells,0) &&
            Tail(packed,0), "Skipped empty cells produced a false completion proof");
    std::copy(savedActual.begin(), savedActual.end(), actual.As<Work>());
    std::printf("Runtime compaction readback: %u reserved -> %u packed faces in stable byte order; "
                "%u rejected inputs, clean empty output, and 3 short copies correctly not publishable\n",
                reserved,total,rejected);
}

void Mesh(Harness& h, UniformScan& scan) {
    // Multirow, multislice and multiworkgroup. Integer-isoradius sphere has
    // exact-zero corners and candidate holes, plus no clipping at the lattice.
    const uint32_t nx = 9, ny = 7, nz = 7, count = nx*ny*nz;
    constexpr uint32_t sentinelSlots = 3;
    const auto sample = [](auto p) {
        const auto x = p.x - 4.0, y = p.y - 3.0, z = p.z - 3.0;
        return float(std::sqrt(x*x+y*y+z*z) - 2.0);
    };
    const auto nodeIndex = [&](uint32_t x, uint32_t y, uint32_t z) {
        return (z * (ny+1) + y) * (nx+1) + x;
    };
    Buffer params, nodes, candidates, offsets, triangles, actual, status;
    h.Alloc(params, 16); *params.As<U4>() = {nx, ny, nz, 0};
    h.Alloc(nodes, sizeof(float)*(nx+1)*(ny+1)*(nz+1));
    for (uint32_t z=0; z <= nz; ++z)
        for (uint32_t y=0; y <= ny; ++y)
            for (uint32_t x=0; x <= nx; ++x)
                nodes.As<float>()[nodeIndex(x,y,z)] = sample(V3{double(x),double(y),double(z)});
    h.Alloc(candidates, sizeof(Work)*(count+sentinelSlots));
    h.Alloc(offsets, sizeof(uint32_t)*count);
    h.Alloc(actual, sizeof(Work)*(count+sentinelSlots));
    h.Alloc(status, sizeof(Work));
    h.Bind(0, params); h.Bind(1, nodes); h.Bind(2, candidates); h.Bind(3, offsets); h.Bind(5, actual); h.Bind(6,status);
    const auto classify = h.Compile("classify.spv", "main");
    const auto validate = h.Compile("validate.spv", "ValidateReservations");
    const auto emit = h.Compile("emit.spv", "EmitMesh");
    const uint32_t groups = (count+63)/64;
    Harness::Fill(candidates, 0xcc);
    h.Dispatch({{classify, groups+1}});
    Require(Tail(candidates, sizeof(Work)*count), "Classifier over-dispatch changed padding");

    uint32_t expectedReserved = 0;
    // Independent CPU topological reference: construct all six corner chains
    // by permutation of XYZ axes; strict positive/negative tested using normal float.
    for (uint32_t z=0; z < nz; ++z) for (uint32_t y=0; y < ny; ++y) for (uint32_t x=0; x<nx; ++x) {
        const unsigned i = (z*ny+y)*nx+x;
        const Work w = candidates.As<Work>()[i];
        std::array<unsigned,3> axes{1,2,4};
        unsigned expected = 0;
        do {
            int inside = 0;
            for (const unsigned c : {0u, axes[0], axes[0] | axes[1], 7u})
                inside += nodes.As<float>()[nodeIndex(x+(c&1),y+((c>>1)&1),z+(c>>2))] < 0;
            expected += std::min(inside, 4-inside);
        } while (std::next_permutation(axes.begin(), axes.end()));
        Require(w == Work{expected,0u}, "Classifier candidate mismatch at cell " + std::to_string(i));
        expectedReserved += w[0];
    }
    const auto reserved = scan.Scan(candidates,offsets,count,12u*count);
    Require(reserved == expectedReserved, "Scan reservation total differs from CPU topology");
    h.Bind(0, params); h.Bind(1, nodes); h.Bind(2, candidates); h.Bind(3, offsets); h.Bind(5, actual); h.Bind(6,status);
    Require(reserved > 0, "Mesh fixture has no work");
    params.As<U4>()->at(3) = reserved;
    h.Alloc(triangles, sizeof(Triangle)*(reserved+sentinelSlots));
    h.Bind(4,triangles);

    auto reset = [&] {
        Harness::Fill(triangles, 0xcc);
        Harness::Fill(actual, 0xcc);
        Harness::Fill(status, 0);
    };
    reset();
    h.Dispatch({{validate, groups}, {emit, groups+1}});
    Require(*status.As<Work>() == Work{0,count}, "Validator did not approve every reservation");
    Require(Tail(actual, sizeof(Work)*count), "Emitter over-dispatch changed metadata padding");
    Require(Tail(triangles, sizeof(Triangle)*reserved), "Emitter changed geometry padding");

    FieldSurface::Mesh reference;
    Require(FieldSurface::Extract({{}, {nx,ny,nz}, nx,ny,nz}, sample, reference) ==
            FieldSurface::Status::Ok, "CPU extractor failed");
    std::vector<bool> matched(reference.indices.size()/3);
    uint32_t emitted = 0, holes = 0;
    double maxError = 0;
    for (uint32_t i=0; i<count; ++i) {
        const Work w = actual.As<Work>()[i];
        const uint32_t offset = offsets.As<uint32_t>()[i];
        const auto bound = candidates.As<Work>()[i][0];
        Require(w[0] <= bound && w[1] == 0, "Emitter actual count/status mismatch");
        if (w[0] < bound) {
            holes += bound-w[0];
            const auto* hole = reinterpret_cast<const unsigned char*>(triangles.As<Triangle>()+offset+w[0]);
            const size_t size = (bound-w[0])*sizeof(Triangle);
            Require(std::all_of(hole, hole+size, [](unsigned char c) { return c==0xcc; }), "Emitter wrote a hole");
        }
        for (uint32_t j=0; j<w[0]; ++j) {
            ++emitted;
            const auto& face = triangles.As<Triangle>()[offset+j];
            for (const auto& v : face)
                Require(v[3]==1 && std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]),
                        "Emitter wrote invalid position");
            bool found = false;
            for (size_t k=0; k<matched.size() && !found; ++k) if (!matched[k])
                for (unsigned shift=0; shift<3 && !found; ++shift) {
                    double error=0;
                    for (unsigned v=0; v<3; ++v) {
                        const auto p=reference.vertices[reference.indices[3*k+((v+shift)%3)]].position;
                        error=std::max({error, std::fabs(face[v][0]-p.x),
                                        std::fabs(face[v][1]-p.y), std::fabs(face[v][2]-p.z)});
                    }
                    if (error <= 3e-6) {
                        found = true;
                        matched[k] = true;
                        maxError = std::max(maxError,error);
                    }
                }
            Require(found, "Software Vulkan produced a face absent or flipped versus CPU");
        }
    }
    Require(holes > 0, "Mesh case missed exact-zero underfill");
    Require(emitted == matched.size() && std::all_of(matched.begin(), matched.end(), [](bool yes){return yes;}),
            "CPU/Vulkan triangulation mismatch");
    if (h.HasWaveOperations()) {
        const auto validateWave = h.Compile("validate_wave.spv", "ValidateReservations");
        std::vector<unsigned char> geometry(triangles.size);
        std::memcpy(geometry.data(),triangles.data,triangles.size);
        reset();
        h.Dispatch({{validateWave, groups}, {emit, groups}});
        Require(*status.As<Work>() == Work{0,count}, "Wave validator should approve every reservation");
        Require(std::memcmp(geometry.data(),triangles.data,triangles.size)==0, "Wave and scalar output differ");
    }

    Compact(h, scan, count, reserved, actual, offsets, triangles, [&](const void* data, unsigned faces) {
        namespace R = UnifiedField::FieldMeshReadback;
        namespace F = FieldSurface;
        const F::Grid grid{{},{nx,ny,nz},nx,ny,nz};
        const R::PackedView view{data,std::size_t(faces)*sizeof(Triangle),sizeof(Triangle),faces};
        F::Mesh soup, indexed;
        R::Statistics oldStats;
        R::IndexedStatistics stats;
        unsigned oldProbes = 0, newProbes = 0;
        Require(R::Decode(grid,view,[&](F::Vec3 p) {++oldProbes; return sample(p);},soup,oldStats) == R::Status::Ok,
                "Vulkan packed triangle soup did not decode");
        Require(R::DecodeIndexed(grid,view,[&](F::Vec3 p) {++newProbes; return sample(p);},indexed,stats) == R::Status::Ok,
                "Vulkan packed indexed triangles did not decode");
        Require(soup.indices.size() == indexed.indices.size() && indexed.vertices.size() == reference.vertices.size(),
                "Vulkan closed sphere geometry counts differ from CPU");
        Require(oldProbes == faces*18 && newProbes == 6*stats.uniquePositions && stats.singularPositions == 0,
                "Indexed readback did not reuse regular gradients");
        std::map<std::array<std::uint32_t,2>,unsigned> incidence;
        double errorRadians = 0.0;
        static_assert(sizeof(F::Vertex) == 6*sizeof(double));
        for (std::size_t i = 0; i < soup.indices.size(); ++i) {
            const auto& expanded = soup.vertices[soup.indices[i]];
            const auto& unique = indexed.vertices[indexed.indices[i]];
            Require(std::memcmp(&expanded,&unique,sizeof(unique)) == 0,
                    "Indexed Vulkan readback changed expanded position/normal bits or triangle order");
            const auto radial = F::detail::unit(F::detail::sub(unique.position,{4,3,3}));
            errorRadians = (std::max)(errorRadians,
                std::acos(std::clamp(F::detail::dot(unique.normal,radial),-1.0,1.0)));
            const auto v = indexed.indices[i], w = indexed.indices[i-i%3+(i+1)%3];
            ++incidence[{(std::min)(v,w),(std::max)(v,w)}];
        }
        for (const auto& entry : incidence)
            Require(entry.second == 2, "Vulkan welded closed sphere retained a crack/nonmanifold edge");
        Require(indexed.vertices.size() + faces == incidence.size() + 2, "Vulkan sphere Euler characteristic");
        Require(errorRadians < 0.003, "Vulkan normal deviates from analytic radial normal");
        std::printf("Indexed Vulkan readback: %u triangles, %zu -> %zu vertices, %u -> %u field probes, "
                    "%llu -> %llu logical peak bytes, max normal angle %.6g rad\n",
                    faces,soup.vertices.size(),indexed.vertices.size(),oldProbes,newProbes,
                    static_cast<unsigned long long>(oldStats.peakBytes),
                    static_cast<unsigned long long>(stats.bytes.peakBytes),errorRadians);
    });
    h.Bind(0, params); h.Bind(1, nodes); h.Bind(2, candidates); h.Bind(3, offsets);
    h.Bind(4, triangles); h.Bind(5, actual); h.Bind(6,status);

    auto Reject = [&](uint32_t validation, uint32_t flag) {
        reset();
        h.Dispatch({{validate, validation}, {emit, groups}});
        Require(Tail(triangles,0), "Rejected chunk wrote triangle data");
        for (uint32_t i=0; i<count; ++i) {
            const Work result = actual.As<Work>()[i];
            Require(result[0]==0 && (result[1]&flag)==flag, "Rejection was not reported at cell "+std::to_string(i));
        }
        if (flag == 2) {
            // Layout errors mark descriptor-visible diagnostic records,
            // including over-dispatched padding. The triangle buffer stays pristine.
            for (uint32_t i=count; i<count+sentinelSlots; ++i)
                Require(actual.As<Work>()[i] == Work{0,2}, "Missing diagnostic on padded metadata");
        } else {
            Require(Tail(actual, sizeof(Work)*count), "Rejected valid layout changed metadata padding");
        }
    };
    auto& first = offsets.As<uint32_t>()[0];
    first=1; Reject(groups,4); first=0; // overflow/overlap in prefix
    Reject(groups-1,4);                  // provably incomplete full-chunk approval
    h.Bind(3,offsets, sizeof(uint32_t)*(count-1));
    Reject(groups,2);                  // actual descriptor range one offset short
    h.Bind(3,offsets);
    h.Bind(6,status, sizeof(uint32_t));
    Reject(groups,2);                  // actual 4-byte descriptor instead of 8-byte status
    h.Bind(6,status);
    auto& invalid = nodes.As<float>()[0];
    invalid = std::numeric_limits<float>::quiet_NaN();
    h.Dispatch({{classify,groups}});
    Require(candidates.As<Work>()[0] == Work{0,1}, "Classifier did not reject nonfinite data");
    Reject(groups,5);
    std::printf("Runtime mesh readback: %u cells, %u emitted outward faces, %u zero-case holes, "
                "max oriented position error %.9g, %s; five invalid chunks write zero triangles\n",
                count, emitted, holes, maxError, h.HasWaveOperations() ? "scalar and WaveOps identical" : "scalar only (no subgroup support)");
}


struct VolumeQuery { uint32_t first, count; float background; uint32_t unused; };
struct VolumeSegment {
    float length, absorption, scattering, emission, incident, lightThroughput, cosine, g;
};
struct VolumeResult { float transmittance, medium, total; uint32_t valid; };
static_assert(sizeof(VolumeQuery) == 16 && sizeof(VolumeSegment) == 32 && sizeof(VolumeResult) == 16,
              "Software Vulkan volume fixture requires the specified scalar layout");
static constexpr uint32_t VolumeMaxSegments = 1024;

void EvaluateVolume(Harness& h) {
    const auto pipeline = h.Compile("volume.spv", "EvaluateVolume");
    std::vector<VolumeQuery> rays;
    std::vector<VolumeSegment> segments;
    const auto append = [&](float background, std::initializer_list<VolumeSegment> s) {
        rays.push_back({static_cast<uint32_t>(segments.size()), static_cast<uint32_t>(s.size()), background, 0});
        segments.insert(segments.end(), s);
    };
    const auto vacuum = [](float length, float emission) -> VolumeSegment {
        return {length, 0.f, 0.f, emission, 0.f, 1.f, 0.f, 0.f};
    };
    append(3.f, {});
    append(2.f, {vacuum(3.f, 200000.f)});
    const VolumeSegment lit{2.25f,.2f,.3f,.03f,8.f,.5f,1.f,.8f};
    auto backlit = lit;
    backlit.cosine = -1.f;
    auto blocked = lit;
    blocked.lightThroughput = 0.f;
    append(0.f,{lit});
    append(0.f,{backlit});
    append(0.f,{blocked});
    const auto brightLayer = static_cast<uint32_t>(rays.size());
    append(1.f,{{1.f,110.f,0.f,0.f,0.f,1.f,0.f,0.f}, vacuum(1.f,1e35f)});
    append(1e35f,{{1.f,150.f,0.f,0.f,0.f,1.f,0.f,0.f}});
    append(1.f,{{1.f,1e-20f,0.f,.125f,0.f,1.f,-.4f,0.f},
                {2.f,0.f,1e-19f,0.f,3.f,1.f,.9f,.4f}, vacuum(0.f, 9.f)});
    // Different segment counts, layer ordering, phase signs, HDR and absorptance.
    for (uint32_t i = 0; i < 70; ++i) {
        const uint32_t count = i % 10;
        rays.push_back({static_cast<uint32_t>(segments.size()), count, static_cast<float>(i % 6), 0});
        for (uint32_t t = 0; t < count; ++t) {
            const float length = 0.05f + .17f * (t + 1);
            const float albedo = .1f * (((i + t) % 8) + 1);
            segments.push_back({length, .05f * (i % 7) * (1.f - albedo), .15f * albedo,
                  .07f * (t % 6), 2.7f * (i % 6), .2f * ((t + i) % 5),
                  -.98f + .19f * t, .12f * (i % 12) - .7f});
        }
    }
    // A genuinely long ray at the production include's maximum, then an
    // otherwise in-bounds allocation whose count exceeds that maximum.
    const auto longStart = static_cast<uint32_t>(segments.size());
    segments.resize(segments.size() + VolumeMaxSegments + 1,
                    VolumeSegment{.03125f, .00001f, .00002f, .0001f, 3.f, .9f, .91f, .7f});
    rays.push_back({longStart, VolumeMaxSegments, 2.f, 0});
    rays.push_back({longStart, VolumeMaxSegments + 1, 2.f, 0});
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float inf = std::numeric_limits<float>::infinity();
    append(0.f,{lit, {1.f, nan, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f}});
    append(0.f,{{-1.f, .1f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f}});
    append(0.f,{{1.f, .1f, 0.f, 0.f, 0.f, 1.1f, 0.f, 0.f}});
    append(0.f,{{1.f, .1f, 0.f, 0.f, 0.f, 1.f, 0.f, -1.f}});
    append(0.f,{{1.f, .1f, 0.f, inf, 0.f, 1.f, 0.f, 0.f}});
    append(0.f,{{1.f, .1f, 0.f, 0.f, 0.f, 1.f, nan, 0.f}});
    append(-1.f,{lit});
    append(nan,{lit});
    rays.push_back({std::numeric_limits<uint32_t>::max(), 1, 1.f, 0});
    rays.push_back({static_cast<uint32_t>(segments.size()-1), 2, 1.f, 0});

    Buffer controls, q, medium, results;
    const uint32_t groups = (static_cast<uint32_t>(rays.size()) + 31u) / 32u + 1u;
    const auto outputCount = groups * 32u;
    h.Alloc(controls, sizeof(U4));
    h.Alloc(q, rays.size() * sizeof(VolumeQuery));
    h.Alloc(medium, segments.size() * sizeof(VolumeSegment));
    h.Alloc(results, outputCount * sizeof(VolumeResult));
    *controls.As<U4>() = {static_cast<uint32_t>(rays.size()), static_cast<uint32_t>(segments.size()), 0, 0};
    std::memcpy(q.data, rays.data(), q.size);
    h.Bind(0, controls);
    h.Bind(1, q);
    h.Bind(2, medium);
    h.Bind(4, results);

    double maxRelative[3]{};
    size_t rejected{};
    float earlierBright{};
    for (unsigned run = 0; run < 2; ++run) {
        if (run != 0) {
            // Same pipeline, new buffer data. Verify it did not consume the
            // previous input or a compiler-generated constant fixture.
            segments[rays[brightLayer].first + 1].emission *= .375f;
            *q.As<VolumeQuery>() = {0, 1, .4f, 0}; // A zero-segment ray now has a finite interval.
            rays[0] = *q.As<VolumeQuery>();
        }
        std::memcpy(medium.data, segments.data(), medium.size);
        Harness::Fill(results, 0xa5);
        h.Dispatch({{pipeline, groups}});
        const auto* actual = results.As<VolumeResult>();
        const float currentBright = actual[brightLayer].medium;
        Require(currentBright > 0.f && (run == 0 || currentBright < earlierBright),
                "Runtime HDR emitter after optically dense layer was lost or stale");
        earlierBright = currentBright;
        for (size_t i = 0; i < rays.size(); ++i) {
            const auto query = rays[i];
            VolumeOptics::Result expected;
            bool ok = query.first <= segments.size() && query.count <= segments.size() - query.first &&
                      query.count <= VolumeMaxSegments;
            if (ok) {
                std::vector<VolumeOptics::Segment> input;
                input.reserve(query.count);
                for (uint32_t k = 0; k < query.count; ++k) {
                    const auto a = segments[query.first + k];
                    input.push_back({a.length, a.absorption, a.scattering, a.emission, a.incident,
                                     a.lightThroughput, a.cosine, a.g});
                }
                ok = VolumeOptics::Integrate(input.data(), input.size(), query.background, expected) ==
                     VolumeOptics::Status::Ok;
            }
            const auto& got = actual[i];
            Require(got.valid == (ok ? 1u : 0u), "Volume validity mismatch at ray " + std::to_string(i));
            if (!ok) {
                Require(got.transmittance == 0.f && got.medium == 0.f && got.total == 0.f,
                        "Rejected volume ray published a nonzero result");
                ++rejected;
                continue;
            }
            const double a[] = {got.transmittance, got.medium, got.total};
            const double b[] = {expected.transmittance, expected.mediumRadiance, expected.radiance};
            for (unsigned channel = 0; channel < 3; ++channel) {
                const double delta = std::abs(a[channel] - b[channel]);
                Require(delta <= (std::max)(1.5e-38, 1e-4 * std::abs(b[channel])),
                        "Runtime volume parity mismatch at ray " + std::to_string(i) + " channel " + std::to_string(channel));
                if (std::abs(b[channel]) > 1e-37)
                    maxRelative[channel] = (std::max)(maxRelative[channel], delta / std::abs(b[channel]));
            }
        }
        for (size_t i = rays.size() * sizeof(VolumeResult); i < results.size; ++i)
            Require(results.As<unsigned char>()[i] == 0xa5, "Volume oversubscribed dispatch tail was overwritten");
    }
    std::printf("Runtime volume readback: %zu rays in two buffer-fed dispatches (%zu invalid), max relative T/S/L %.9g / %.9g / %.9g, both tails untouched\n",
                2 * rays.size(), rejected, maxRelative[0], maxRelative[1], maxRelative[2]);
}

struct AmbientQuery {
    F4 positionRadius, normalOffset, lowerTolerance, upperError;
    U4 programBudget;
    float authoredAO;
    uint32_t rays, evaluationBudget, padding;
};
struct AmbientResult { float materialAO; uint32_t status, evaluations, completedRays; };
static_assert(sizeof(AmbientQuery) == 96 && sizeof(AmbientResult) == 16,
              "AO HLSL fixture query/result must match the bound scalar buffer layout");

void EvaluateAmbient(Harness& h) {
    namespace C = UnifiedField::FieldLighting;
    namespace T = UnifiedField::FieldTrace;
    using UnifiedField::FieldKind;
    using UnifiedField::DistanceQuality;
    using UnifiedField::Sample;
    const auto pipeline = h.Compile("ambient.spv", "EvaluateAmbient");
    // Only axis-aligned planes and a small local box are covered in this proof
    // fixture. Each binary32 plane operation reduces to an axis subtraction
    // from a representable anchor. Unit-axis normalization is exact. Local
    // ray multiplication, addition and plane subtraction are bounded by the
    // absolute allowance below across [-8,8] and ray distances up to four.
    constexpr float Allowance = 8e-6f;
    const std::vector<Node> nodes{
        {{0,2,0,0},{0,-1,0,0},{4,0,0,0}},   // roof y=2 (solid above)
        {{0,0,0,0},{0,1,0,0},{4,0,0,0}},    // ground y=0 (solid below)
        {{0,1,0,0},{0,1,0,0},{4,0,0,0}},    // receiver starts inside
        {{0,0,0,0},{0,0,0,0},{127,0,0,0}},  // malformed field program
        {{0,.5f,0,0},{0,-1,0,0},{4,0,0,0}}, // closer roof
    };
    constexpr uint32_t Resolved = 0, Invalid = 2, Unresolved = 3;
    struct Case { AmbientQuery query; uint32_t status; double visibility; };
    const auto base = [](uint32_t first, float distance, float authored, uint32_t rays = 64u) {
        return AmbientQuery{{0,0,0,distance}, {0,1,0,1.f/256.f}, {-8,-8,-8,.0002f}, {8,8,8,Allowance},
                            {first,1,256,0}, authored, rays, 16385, 0};
    };
    std::vector<Case> cases{
        {base(0,4.f,.91f),Resolved,.25},
        {base(0,4.f,.125f),Resolved,.25},
        {base(0,1.f,.72f),Resolved,1.f},
        {base(1,4.f,.8f),Resolved,1.f},
        {base(2,4.f,.73f),Unresolved,0.},
        {base(3,4.f,.74f),Invalid,0.},
        {base(4,2.f,.87f),Resolved,.0625}
    };
    auto few = base(0,4.f,.81f);
    few.evaluationBudget = 120;
    cases.push_back({few,Unresolved,0.});
    auto offset = base(0,4.f,.81f);
    offset.normalOffset[3] = offset.lowerTolerance[3] * .5f;
    cases.push_back({offset,Invalid,0.});
    auto bounds = base(0,4.f,.83f);
    bounds.lowerTolerance[0] = -.1f;
    bounds.upperError[0] = .1f;
    cases.push_back({bounds,Invalid,0.});
    cases.push_back({base(0,4.f,.84f,65),Invalid,0.});
    auto error = base(0,4.f,.86f);
    error.upperError[3] = -Allowance;
    cases.push_back({error,Invalid,0.});
    for (uint32_t i = 0; i < 12; ++i)
    {
        const float authored = .29f + .043f * i;
        cases.push_back({base(i % 2, (i % 3) ? 4.f : 1.f, authored, 32u),
                         Resolved, (i % 2 == 0 && i % 3) ? .25 : 1.});
    }
    Buffer constants, shapes, inputs, output;
    const uint32_t groups = (static_cast<uint32_t>(cases.size())+15u)/16u + 1u;
    h.Alloc(constants, sizeof(U4));
    h.Alloc(shapes, nodes.size()*sizeof(Node));
    h.Alloc(inputs, cases.size()*sizeof(AmbientQuery));
    h.Alloc(output, groups*16u*sizeof(AmbientResult));
    *constants.As<U4>() = {static_cast<uint32_t>(cases.size()),0,0,0};
    std::memcpy(shapes.data,nodes.data(),shapes.size);
    h.Bind(0,constants); h.Bind(1,shapes); h.Bind(2,inputs); h.Bind(4,output);
    size_t resolved=0, failed=0;
    for (unsigned run = 0; run < 2; ++run) {
        if (run) {
            // Rebind values in the same allocated input, including a changed
            // graph first node. Reference must follow the runtime data.
            cases[0] = {base(4,2.f,.91f),Resolved,.0625};
            cases[2] = {base(0,4.f,.4f),Resolved,.25};
        }
        for (size_t i = 0; i < cases.size(); ++i)
            inputs.As<AmbientQuery>()[i] = cases[i].query;
        Harness::Fill(output,0xa5);
        h.Dispatch({{pipeline,groups}});
        const auto* data = output.As<AmbientResult>();
        for (size_t i=0; i<cases.size(); ++i) {
            const auto& ci=cases[i];
            const auto& got=data[i];
            Require(got.status==ci.status, "AO status mismatch at " + std::to_string(i) + ": " + std::to_string(got.status));
            Require(got.evaluations<=ci.query.evaluationBudget && got.completedRays<=ci.query.rays, "AO budget/tail invalid");
            if (ci.status==Resolved) {
                const auto node=ci.query.programBudget[0];
                const auto field=[&](V3 p) { return Sample{(p.y-nodes[node].a[1])*nodes[node].b[1],0,
                                                       FieldKind::SignedSurface,DistanceQuality::Exact}; };
                const T::Bounds bounds{{-8,-8,-8},{8,8,8}};
                C::Options opts;
                opts.hitTolerance=ci.query.lowerTolerance[3];
                opts.normalOffset=ci.query.normalOffset[3];
                C::Result cpu;
                Require(C::HemisphereVisibility({{0,0,0},{0,1,0}},
                        {ci.query.positionRadius[3],ci.query.rays},bounds,field,opts,cpu)==C::Status::Ok,
                        "AO CPU oracle did not resolve");
                Require(cpu.visibility==ci.visibility, "AO CPU vs axis-plane analytic visibility");
                const float expected=(std::min)(ci.query.authoredAO,static_cast<float>(cpu.visibility));
                Require(got.materialAO==expected && got.completedRays==ci.query.rays, "AO C++/Vulkan value mismatch");
                ++resolved;
            } else {
                Require(got.materialAO==ci.query.authoredAO, "Unresolved AO replaced authored value");
                ++failed;
            }
        }
        Require(data[7].evaluations==cases[7].query.evaluationBudget && data[7].completedRays>0 &&
                data[7].completedRays<cases[7].query.rays, "AO total budget did not abort a partial hemisphere");
        for (size_t j=cases.size()*sizeof(AmbientResult);j<output.size;++j)
            Require(output.As<unsigned char>()[j]==0xa5, "AO dispatch wrote output tail");
    }
    std::printf("Runtime field AO: %zu resolved bit-exact vs CPU/analytic, %zu invalid or unresolved kept authored AO, tails unchanged\n",
                resolved, failed);
}

struct FieldGBufferQuery {
    F4 originMin, directionMax, normalT, albedoDepthError, materialAO, emissionSceneZ, shadow, certificate;
    U4 proof;
};
struct FieldGBufferInput {
    FieldGBufferQuery query;
    std::array<F4,4> view, projection;
};
struct FieldGBufferResult {
    std::array<F4,6> mrt;
    F4 projection;
    U4 status;
};
static_assert(sizeof(FieldGBufferInput)==272 && sizeof(FieldGBufferResult)==128, "Field GBuffer software fixture layout");

void EvaluateFieldGBuffer(Harness& h) {
    constexpr uint32_t Written=0, None=1, Invalid=2, Ambiguous=3, Occluded=4, Clipped=5;
    constexpr F4 Origin = {0,0,0,2};
    constexpr F4 Direction = {.08f,-.05f,1.f,2};
    constexpr F4 Normal = {3.f,4.f,0.f,2};
    constexpr F4 Albedo = {.61f,.24f,.08f,2e-6f};
    constexpr F4 Material = {.2f,.55f,.04f,.72f};
    constexpr F4 Emission = {3.f,.4f,.05f,0.f};
    constexpr F4 Shadow = {.2f,.15f,.9f,0.f};
    struct Case { FieldGBufferInput input; uint32_t status; bool orthographic; };
    const auto make = [&](bool ortho, bool jitter) {
        const float jx=jitter ? .001953125f : 0.f;
        const float jy=jitter ? -.0009765625f : 0.f;
        Case c{};
        c.input.query={Origin, Direction, Normal, Albedo, Material, Emission, Shadow, {.002f,0,0,0}, {1,0,0,0}};
        c.input.view={F4{1,0,0,0},F4{0,1,0,0},F4{0,0,1,0},F4{0,0,0,1}};
        c.input.projection={F4{1.25f,0,0,0},F4{0,1.5f,0,0},
            ortho?F4{0,0,-.125f,0}:F4{jx,jy,0,1},
            ortho?F4{jx,jy,1.125f,1}:F4{0,0,.125f,0}};
        c.status=Written;
        c.orthographic=ortho;
        return c;
    };
    std::vector<Case> cases{make(false,false),make(false,true),make(true,false),make(true,true)};
    auto p=make(false,true);
    p.input.view[3]={.31f,-.27f,.5f,1}; // Distinguish the two ordered matrices.
    cases.push_back(p);
    p=make(true,true);
    p.input.view[3]={-.44f,.27f,.75f,1};
    cases.push_back(p);
    p=make(false,false);
    p.input.query.originMin[3]=p.input.query.directionMax[3]=p.input.query.normalT[3]=.125f;
    cases.push_back(p); // Reversed near plane = 1, no remap.
    p=make(false,true);
    p.input.query.proof[0]=2;
    p.input.query.directionMax[3]=2.001f;
    p.input.query.normalT[3]=2.0005f;
    p.input.query.emissionSceneZ[3]=.04f;
    cases.push_back(p); // entire narrow interval nearer than old geometry
    p.input.query.emissionSceneZ[3]=.06248f;
    p.status=Ambiguous;
    cases.push_back(p);
    p.input.query.emissionSceneZ[3]=.08f;
    p.status=Occluded;
    cases.push_back(p);
    p.input.query.certificate[0]=.0001f;
    p.status=Invalid;
    cases.push_back(p);
    p=make(false,false);
    p.input.query.emissionSceneZ[3]=.0625f;
    p.status=Ambiguous; // don't overwrite a depth tie
    cases.push_back(p);
    p.input.query.emissionSceneZ[3]=.06f;
    p.input.query.albedoDepthError[3]=.003f;
    cases.push_back(p); // precise-looking candidate is not proved nearer
    p=make(false,true);
    p.input.query.proof[0]=3;
    p.status=None;
    cases.push_back(p);
    p.input.query.proof[0]=0;
    cases.push_back(p);
    p.input.query.proof[0]=255;
    p.status=Invalid;
    cases.push_back(p);
    p=make(false,true);
    p.input.query.normalT={0,0,0,2};
    p.status=Invalid;
    cases.push_back(p);
    p=make(true,true);
    p.input.query.materialAO[1]=1.1f;
    p.status=Invalid;
    cases.push_back(p);
    p=make(false,false);
    p.input.query.emissionSceneZ[0]=1e5f;
    p.status=Invalid;
    cases.push_back(p);
    p=make(true,false);
    p.input.query.originMin[3]=p.input.query.directionMax[3]=p.input.query.normalT[3]=9.f;
    p.status=Clipped; // zero is the clear sentinel: no geometry payload
    cases.push_back(p);
    p=make(false,false);
    p.input.view[3][2]=-3.f; // behind camera
    p.status=Clipped;
    cases.push_back(p);
    p=make(true,false);
    p.input.query.directionMax[0]=4.f; // outside XY clip
    p.status=Clipped;
    cases.push_back(p);
    p=make(false,false);
    p.input.query.originMin[3]=p.input.query.directionMax[3]=p.input.query.normalT[3]=.1f;
    p.status=Clipped; // in front of reverse-Z near plane, not saturated to 1
    cases.push_back(p);
    p=make(false,false);
    p.input.query.originMin[0]=std::numeric_limits<float>::quiet_NaN();
    p.status=Invalid;
    cases.push_back(p);

    const auto pipeline=h.Compile("field_gbuffer.spv","EvaluateGBuffer");
    Buffer control,input,out;
    const uint32_t groups=(static_cast<uint32_t>(cases.size())+15u)/16u+1u;
    h.Alloc(control,sizeof(U4));
    h.Alloc(input,cases.size()*sizeof(FieldGBufferInput));
    h.Alloc(out,groups*16u*sizeof(FieldGBufferResult));
    *control.As<U4>()={static_cast<uint32_t>(cases.size()),0,0,0};
    h.Bind(0,control); h.Bind(1,input); h.Bind(4,out);

    FieldGBufferResult initial{};
    for (size_t part=0; part<6; ++part)
        initial.mrt[part]={float(.1*part),.6f,.2f,.7f};
    initial.projection={.81f,.2f,.87f,.87f};
    initial.status={87,79,53,11};
    double maxDepthError=0, maxUvError=0, maxReconstruction=0;
    size_t written=0, preserved=0;
    for (unsigned run=0;run<2;++run) {
        if (run) {
            // Change both camera and proof input under the same pipeline.
            cases[0]=make(false,true);
            cases[0].input.view[3]={-.12f,.08f,.7f,1};
            cases[1].input.query.emissionSceneZ[3]=.9f;
            cases[1].status=Occluded;
            cases[3].input.query.proof[0]=3;
            cases[3].status=None;
        }
        Harness::Fill(out,0x97);
        for (size_t i=0;i<cases.size();++i) {
            input.As<FieldGBufferInput>()[i]=cases[i].input;
            out.As<FieldGBufferResult>()[i]=initial;
        }
        h.Dispatch({{pipeline,groups}});
        const auto* v=out.As<FieldGBufferResult>();
        for (size_t i=0;i<cases.size();++i) {
            const auto& c=cases[i];
            const auto& a=v[i];
            Require(a.status[0]==c.status, "Field MRT fixture status " + std::to_string(i) + " actual " + std::to_string(a.status[0]));
            Require(a.status[1]==79 && a.status[2]==53 && a.status[3]==11,"Field MRT fixture modified metadata tail");
            if (c.status!=Written) {
                Require(a.mrt==initial.mrt && a.projection==initial.projection,"Field MRT fixture overwrote rejected geometry");
                ++preserved;
                continue;
            }
            const auto& x=c.input;
            const auto& q=x.query;
            // Independent conventional row-vector raster transform, with
            // CPU binary64 accumulation. In this fixture view is a translation.
            const double t=q.normalT[3];
            double point[3]{};
            double camera[3]{};
            for (unsigned j=0;j<3;++j) {
                point[j]=q.originMin[j]+q.directionMax[j]*t;
                camera[j]=point[j]+x.view[3][j];
            }
            const double w=c.orthographic?1.:camera[2];
            const double jx=c.orthographic?x.projection[3][0]:x.projection[2][0];
            const double jy=c.orthographic?x.projection[3][1]:x.projection[2][1];
            const double z=c.orthographic?x.projection[3][2]+x.projection[2][2]*camera[2]:x.projection[3][2]/w;
            const double u=.5+.5*(camera[0]*x.projection[0][0]/w+jx);
            const double vy=.5-.5*(camera[1]*x.projection[1][1]/w+jy);
            maxDepthError=(std::max)(maxDepthError,std::abs(a.projection[2]-z));
            maxUvError=(std::max)({maxUvError,std::abs(a.projection[0]-u),std::abs(a.projection[1]-vy)});
            Require(std::abs(a.projection[2]-z)<2e-7 && std::abs(a.projection[0]-u)<2e-7 &&
                    std::abs(a.projection[1]-vy)<2e-7,"Field MRT differs from jittered raster clip");
            const double reconstructedZ=c.orthographic
                ? (a.projection[2]-x.projection[3][2])/x.projection[2][2]
                : x.projection[3][2]/a.projection[2];
            const double reconstructedW=c.orthographic?1.:reconstructedZ;
            const double rx=(2.0*a.projection[0]-1.0-jx)*reconstructedW/x.projection[0][0]-x.view[3][0];
            const double ry=(1.0-2.0*a.projection[1]-jy)*reconstructedW/x.projection[1][1]-x.view[3][1];
            const double reconstruction=(std::max)({std::abs(rx-point[0]),std::abs(ry-point[1]),
                                                    std::abs(reconstructedZ-x.view[3][2]-point[2])});
            maxReconstruction=(std::max)(maxReconstruction,reconstruction);
            Require(reconstruction<2e-6,"Field MRT inverse jittered reconstruction differs from geometry");
            Require(a.mrt[2]==F4{a.projection[2],a.projection[2],a.projection[2],a.projection[2]} &&
                    a.projection[2]==a.projection[3],"Field MRT and hardware depth candidates differ");
            Require(a.mrt[0]==F4{q.albedoDepthError[0],q.albedoDepthError[1],q.albedoDepthError[2],1.f} &&
                    a.mrt[3]==F4{q.materialAO[0],q.materialAO[1],q.materialAO[2],11.f} &&
                    a.mrt[4]==q.shadow && a.mrt[5]==F4{q.emissionSceneZ[0],q.emissionSceneZ[1],q.emissionSceneZ[2],q.materialAO[3]},
                    "Field MRT wrote incompatible color/material/shadow/emission payload");
            Require(std::abs(a.mrt[1][0]-.8f)<1e-7 && std::abs(a.mrt[1][1]-.9f)<1e-7 &&
                    a.mrt[1][2]==.5f && a.mrt[1][3]==0.f,"Field MRT world normal/POM encoding differs");
            ++written;
        }
        for (size_t j=cases.size()*sizeof(FieldGBufferResult); j<out.size; ++j)
            Require(out.As<unsigned char>()[j]==0x97,"Field MRT fixture dispatch tail overwritten");
    }
    std::printf("Runtime field GBuffer: %zu compatible writes, %zu preserved; max depth %.9g, UV %.9g, reconstructed position %.9g\n",
                written,preserved,maxDepthError,maxUvError,maxReconstruction);
}

struct AnalyticSphereRay { F4 originMin, directionMax, tolerance; U4 program; };
struct AnalyticSphereHit { F4 normalT; float lower, upper; uint32_t material,status; };
struct AnalyticSphereInput {
    AnalyticSphereRay ray;
    FieldGBufferInput material;
};
struct AnalyticSphereResult {
    AnalyticSphereHit hit;
    FieldGBufferResult gbuffer;
};
static_assert(sizeof(AnalyticSphereRay)==64 && sizeof(AnalyticSphereHit)==32 &&
              sizeof(AnalyticSphereInput)==336 && sizeof(AnalyticSphereResult)==160, "Analytic Sphere shader fixture ABI");

long double SphereOracle(const AnalyticSphereRay& ray, const Node& n) {
    long double aa=0, bb=0, cc=-static_cast<long double>(n.a[3])*n.a[3];
    for (unsigned j=0;j<3;++j) {
        const long double d=ray.directionMax[j], m=static_cast<long double>(ray.originMin[j])-n.a[j];
        aa+=d*d; bb+=m*d; cc+=m*m;
    }
    const long double disc=bb*bb-aa*cc;
    if (disc<0)
        return std::numeric_limits<long double>::infinity();
    const long double root=std::sqrt(disc);
    for (const auto t : {(-bb-root)/aa,(-bb+root)/aa})
        if (t>=ray.originMin[3] && t<=ray.directionMax[3])
            return t;
    return std::numeric_limits<long double>::infinity();
}

void EvaluateAnalyticSphere(Harness& h) {
    constexpr uint32_t Hit=0, Miss=1, Invalid=2, Unresolved=3, Unsupported=4;
    constexpr uint32_t Writes=0, NoGeometry=1, Ambiguous=3, Occluded=4;
    const std::vector<Node> nodes{
        {{0,0,5,1},{},{0,67,0,0}},
        {{0,0,5,0},{1,1,1,0},{1,22,0,0}},
        {{0,0,5,-1},{},{0,35,0,0}},
        {{0,0,5,.75f},{},{0,59,0,0}},
        {{0,0,512,.25f},{},{0,73,0,0}}
    };
    struct Case { AnalyticSphereInput in; uint32_t hit,render; };
    const auto base = [&](bool jitter=false) {
        Case c{};
        c.in.ray={{0,0,0,0},{0,0,1,16},{.01f,0,0,0},{0,1,0,0}};
        c.in.material.query.albedoDepthError={.2f,.55f,.3f,2e-6f};
        c.in.material.query.materialAO={.1f,.6f,.04f,.72f};
        c.in.material.query.emissionSceneZ={.8f,.2f,.1f,0};
        c.in.material.query.shadow={.45f,.2f,.8f,0};
        // Intentionally set a bogus caller proof; the Sphere adapter MUST
        // replace it with its own proven bracket or publish no geometry.
        c.in.material.query.proof={1,0,0,0};
        c.in.material.view={F4{1,0,0,0},F4{0,1,0,0},F4{0,0,1,0},F4{0,0,0,1}};
        const float jx=jitter?.001953125f:0, jy=jitter?-.0009765625f:0;
        c.in.material.projection={F4{1.25f,0,0,0},F4{0,1.5f,0,0},F4{jx,jy,0,1},F4{0,0,.125f,0}};
        c.hit=Hit;
        c.render=Writes;
        return c;
    };
    std::vector<Case> cases{base(),base(true)};
    auto c=base();
    c.in.ray.originMin[2]=5.f; // Inside-origin ray, select exit (not negative entry).
    cases.push_back(c);
    c=base();
    c.in.ray.originMin[3]=4.5f; // Near plane starts inside, same first exit.
    cases.push_back(c);
    c=base();
    c.in.ray.directionMax[2]=1.25f; // Parameter is not metre length unless the direction is unit.
    cases.push_back(c);
    c=base();
    c.in.ray.program[0]=3;
    cases.push_back(c);
    c=base();
    c.in.ray.program[0]=4;
    c.in.ray.directionMax[3]=1024;
    c.in.ray.tolerance[0]=.1f;
    cases.push_back(c); // distant small sphere on-axis; stable candidate and signed proof
    c=base();
    c.in.material.query.emissionSceneZ[3]=.047f; // closer conventional geometry
    c.render=Occluded;
    cases.push_back(c);
    c.in.material.query.emissionSceneZ[3]=.03125f;
    c.render=Ambiguous;
    cases.push_back(c);

    c=base();
    c.in.ray.originMin[3]=4.f; // Mathematically exactly the entry; no strict initial sign.
    c.hit=Unresolved; c.render=NoGeometry;
    cases.push_back(c);
    c=base();
    c.in.ray.directionMax[3]=4.f; // Hit exactly at terminal clip boundary; don't move past it.
    c.hit=Unresolved; c.render=NoGeometry;
    cases.push_back(c);
    c=base();
    c.in.ray.originMin[0]=1.f;
    c.hit=Unresolved; c.render=NoGeometry; // Exact tangent; not a proved crossing.
    cases.push_back(c);
    c.in.ray.originMin[0]=std::nextafter(1.f,0.f);
    cases.push_back(c); // Almost tangent; width/sign proof intentionally fails.
    c.in.ray.originMin[0]=1.00025f;
    c.hit=Miss;
    cases.push_back(c); // Near tangent but distinguishably outside.
    c=base();
    c.in.ray.directionMax[3]=3.9f;
    c.hit=Miss; c.render=NoGeometry;
    cases.push_back(c);
    c=base();
    c.in.ray.directionMax[2]=-1.f;
    c.hit=Miss; c.render=NoGeometry;
    cases.push_back(c);
    c=base();
    c.in.ray.program[0]=1; c.hit=Unsupported; c.render=NoGeometry;
    cases.push_back(c);
    c.in.ray.program={0,2,0,0};
    cases.push_back(c);
    c.in.ray.program={std::numeric_limits<uint32_t>::max(),1,0,0};
    c.hit=Invalid;
    cases.push_back(c);
    c=base();
    c.in.ray.program[0]=2; c.hit=Invalid; c.render=NoGeometry;
    cases.push_back(c);
    c=base(); c.in.ray.directionMax[0]=std::numeric_limits<float>::denorm_min();
    c.hit=Invalid; c.render=NoGeometry; cases.push_back(c);
    for (unsigned i=0;i<96;++i) {
        c=base(i%2!=0);
        c.in.ray.originMin[0]=float(int(i%11)-5)*.063f;
        c.in.ray.originMin[1]=float(int(i%13)-6)*.059f;
        c.in.ray.directionMax[0]=float(int(i%7)-3)*.0063f;
        c.in.ray.directionMax[1]=float(int(i%5)-2)*.008f;
        cases.push_back(c);
    }

    const auto pipeline=h.Compile("field_sphere.spv","EvaluateSphere");
    Buffer control,packed,input,out;
    const uint32_t groups=(static_cast<uint32_t>(cases.size())+15u)/16u+1u;
    h.Alloc(control,sizeof(U4)); h.Alloc(packed,nodes.size()*sizeof(Node));
    h.Alloc(input,cases.size()*sizeof(AnalyticSphereInput)); h.Alloc(out,groups*16u*sizeof(AnalyticSphereResult));
    *control.As<U4>()={static_cast<uint32_t>(cases.size()),0,0,0};
    std::memcpy(packed.data,nodes.data(),packed.size);
    h.Bind(0,control); h.Bind(1,packed); h.Bind(2,input); h.Bind(4,out);
    FieldGBufferResult initial{};
    for (size_t part=0;part<6;++part) initial.mrt[part]={float(part)*.1f,.4f,.5f,.6f};
    initial.projection={.25f,.5f,.7f,.7f};
    double maxWidth=0,maxDepth=0;
    size_t proved=0,written=0,preserved=0;
    for (unsigned run=0;run<2;++run) {
        if (run) {
            cases[0].in.ray.program[0]=3;
            cases[1].in.ray.originMin[0]=1.00025f;
            cases[1].hit=Miss; cases[1].render=NoGeometry;
        }
        Harness::Fill(out,0x87);
        for (size_t i=0;i<cases.size();++i) {
            input.As<AnalyticSphereInput>()[i]=cases[i].in;
            out.As<AnalyticSphereResult>()[i].gbuffer=initial;
        }
        h.Dispatch({{pipeline,groups}});
        const auto* result=out.As<AnalyticSphereResult>();
        for (size_t i=0;i<cases.size();++i) {
            const auto& x=cases[i];
            const auto& a=result[i];
            Require(a.hit.status==x.hit,"Sphere proof status at "+std::to_string(i)+" actual "+std::to_string(a.hit.status));
            Require(a.gbuffer.status[0]==x.render,"Sphere GBuffer status at "+std::to_string(i)+" actual "+std::to_string(a.gbuffer.status[0]));
            if (x.hit==Hit) {
                const auto& node=nodes[x.in.ray.program[0]];
                const auto expected=SphereOracle(x.in.ray,node);
                Require(expected>=a.hit.lower && expected<=a.hit.upper && a.hit.normalT[3]>=a.hit.lower &&
                    a.hit.normalT[3]<=a.hit.upper && a.hit.upper-a.hit.lower<=x.in.ray.tolerance[0] &&
                    a.hit.material==node.meta[1],"Sphere bracket excluded true first root or lost packed material");
                maxWidth=(std::max)(maxWidth,static_cast<double>(a.hit.upper)-a.hit.lower);
                ++proved;
            }
            if (x.render==Writes) {
                const double selectedZ=x.in.ray.originMin[2]+double(a.hit.normalT[3])*x.in.ray.directionMax[2];
                const double zError=std::abs(.125/selectedZ-a.gbuffer.mrt[2][0]);
                maxDepth=(std::max)(maxDepth,zError);
                Require(zError<2e-7 && a.gbuffer.mrt[2][0]==a.gbuffer.projection[3] &&
                        a.gbuffer.mrt[1][3]==0.f && a.gbuffer.mrt[3][3]==11.f &&
                        a.gbuffer.mrt[5][3]==x.in.material.query.materialAO[3],"Sphere does not match ordinary reverse-Z PBR MRT");
                ++written;
            } else {
                Require(a.gbuffer.mrt==initial.mrt && a.gbuffer.projection==initial.projection,"Sphere changed unproven/occluded GBuffer");
                ++preserved;
            }
        }
        for (size_t i=cases.size()*sizeof(AnalyticSphereResult);i<out.size;++i)
            Require(out.As<unsigned char>()[i]==0x87,"Sphere dispatch overwrote tail");
    }
    std::printf("Runtime field Sphere: %zu certified first-root brackets, %zu ordinary MRT writes / %zu preserved; max bracket %.9g, depth error %.9g\n",
                proved,written,preserved,maxWidth,maxDepth);
}

int main() {
    try {
        Harness h;
        h.Init();
        Evaluate(h);
        UniformScan scan(h);
        VerifyUniformScan(h,scan);
        Mesh(h,scan);
        EvaluateVolume(h);
        EvaluateAmbient(h);
        EvaluateFieldGBuffer(h);
        EvaluateAnalyticSphere(h);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "%s\n", e.what());
        return 1;
    }
}
