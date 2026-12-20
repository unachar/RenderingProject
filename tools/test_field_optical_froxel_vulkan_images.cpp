/*
  Real Vulkan RGBA16F Texture3D -> RGBA16F 2D preview, CPU ICD only.
  "$DXC" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-s-shift 2 0 -fvk-u-shift 4 0 -T cs_6_0 -O3 -WX -Ges -E Preview -D UNIFIED_OPTICAL_PREVIEW_VULKAN_IMAGE_TEST=1 shader/hlsl/UnifiedFieldOpticalFroxelPreviewCS.hlsl -Fo /tmp/field-optical-image.spv
  c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -I "$VULKAN_INCLUDE" -I source tools/test_field_optical_froxel_vulkan_images.cpp -l:libvulkan.so.1 -o /tmp/field-optical-vulkan-images
  /tmp/field-optical-vulkan-images /tmp/field-optical-image.spv
*/
#define UNIFIED_OPTICAL_IMAGE_FIXTURE
#include "test_field_optical_froxel_software.cpp"
#undef UNIFIED_OPTICAL_IMAGE_FIXTURE

namespace
{
    constexpr VkFormat Rgba16 = VK_FORMAT_R16G16B16A16_SFLOAT;
    using HalfPixel = std::array<std::uint16_t, 4>;
    using ExtraUniform = std::array<std::uint32_t,20>;
    struct TextureAllocation
    {
        VkDevice device = VK_NULL_HANDLE;
        VkImage handle = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
        VkExtent3D extent{};
        ~TextureAllocation()
        {
            if (view) vkDestroyImageView(device, view, nullptr);
            if (handle) vkDestroyImage(device, handle, nullptr);
            if (memory) vkFreeMemory(device, memory, nullptr);
        }
    };

    class ImageFixture
    {
        VkInstance instance{};
        VkPhysicalDevice physical{};
        VkDevice device{};
        VkQueue queue{};
        VkCommandPool pool{};
        VkCommandBuffer cmd{};
        VkDescriptorSetLayout layout{};
        VkPipelineLayout pipelineLayout{};
        VkDescriptorPool descriptors{};
        VkDescriptorSet set{};
        VkPipeline pipeline{};
        VkSampler sampler{};
        VkPhysicalDeviceMemoryProperties memory{};
        bool separateMask = false;

        VkDeviceMemory Memory(VkMemoryRequirements req, VkMemoryPropertyFlags flags) const
        {
            unsigned type = 0;
            for (; type < memory.memoryTypeCount; ++type)
                if ((req.memoryTypeBits & (1u << type)) &&
                    (memory.memoryTypes[type].propertyFlags & flags) == flags)
                    break;
            Require(type < memory.memoryTypeCount, "Vulkan image fixture: suitable memory type");
            auto ai = Struct<VkMemoryAllocateInfo>(VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO);
            ai.memoryTypeIndex = type;
            ai.allocationSize = req.size;
            VkDeviceMemory allocated{};
            CALL(vkAllocateMemory(device, &ai, nullptr, &allocated));
            return allocated;
        }

        void HostBuffer(Buffer& b, VkDeviceSize bytes, VkBufferUsageFlags usage) const
        {
            b.device = device; b.size = bytes;
            auto ci = Struct<VkBufferCreateInfo>(VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO);
            ci.size = bytes; ci.usage = usage;
            CALL(vkCreateBuffer(device, &ci, nullptr, &b.handle));
            VkMemoryRequirements requirements{};
            vkGetBufferMemoryRequirements(device, b.handle, &requirements);
            b.memory = Memory(requirements, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
            CALL(vkBindBufferMemory(device, b.handle, b.memory, 0));
            CALL(vkMapMemory(device, b.memory, 0, bytes, 0, &b.data));
        }

        void Texture(TextureAllocation& img, VkExtent3D extent, bool volume, VkImageUsageFlags usage) const
        {
            img.device = device; img.extent = extent;
            auto ci = Struct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
            ci.imageType = volume ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
            ci.format = Rgba16; ci.extent = extent; ci.mipLevels = 1; ci.arrayLayers = 1;
            ci.samples = VK_SAMPLE_COUNT_1_BIT;
            ci.tiling = VK_IMAGE_TILING_OPTIMAL; ci.usage = usage;
            ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            CALL(vkCreateImage(device, &ci, nullptr, &img.handle));
            VkMemoryRequirements requirements{};
            vkGetImageMemoryRequirements(device, img.handle, &requirements);
            img.memory = Memory(requirements, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
            CALL(vkBindImageMemory(device, img.handle, img.memory, 0));
            auto view = Struct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
            view.image = img.handle;
            view.viewType = volume ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
            view.format = ci.format;
            view.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            CALL(vkCreateImageView(device, &view, nullptr, &img.view));
        }

        void Transition(TextureAllocation& image, VkImageLayout oldLayout, VkImageLayout newLayout,
                        VkPipelineStageFlags before, VkPipelineStageFlags after,
                        VkAccessFlags beforeAccess, VkAccessFlags afterAccess) const
        {
            auto b = Struct<VkImageMemoryBarrier>(VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER);
            b.srcAccessMask = beforeAccess; b.dstAccessMask = afterAccess;
            b.oldLayout = oldLayout; b.newLayout = newLayout;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = image.handle;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCmdPipelineBarrier(cmd, before, after, 0, 0, nullptr, 0, nullptr, 1, &b);
        }

        void InitPipeline(const char* path,const char* entry)
        {
            constexpr std::array<VkDescriptorType,4> kinds{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_SAMPLER, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
            std::array<VkDescriptorSetLayoutBinding,5> bindings{};
            std::array<VkDescriptorPoolSize,4> sizes{};
            for (unsigned i = 0; i < kinds.size(); ++i)
            {
                bindings[i] = {i == 3 ? 4u : i, kinds[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
                sizes[i] = {kinds[i], 1};
            }
            if (separateMask)
            {
                bindings[4] = {3u,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,1,VK_SHADER_STAGE_COMPUTE_BIT,nullptr};
                sizes[0].descriptorCount = 2;
            }
            auto li = Struct<VkDescriptorSetLayoutCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO);
            li.bindingCount = separateMask ? 5u : 4u; li.pBindings = bindings.data();
            CALL(vkCreateDescriptorSetLayout(device, &li, nullptr, &layout));
            auto pi = Struct<VkPipelineLayoutCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO);
            pi.setLayoutCount = 1; pi.pSetLayouts = &layout;
            CALL(vkCreatePipelineLayout(device, &pi, nullptr, &pipelineLayout));
            auto di = Struct<VkDescriptorPoolCreateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO);
            di.maxSets = 1; di.poolSizeCount = sizes.size(); di.pPoolSizes = sizes.data();
            CALL(vkCreateDescriptorPool(device, &di, nullptr, &descriptors));
            auto ai = Struct<VkDescriptorSetAllocateInfo>(VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO);
            ai.descriptorPool = descriptors; ai.descriptorSetCount = 1; ai.pSetLayouts = &layout;
            CALL(vkAllocateDescriptorSets(device, &ai, &set));
            auto si = Struct<VkSamplerCreateInfo>(VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO);
            si.magFilter = si.minFilter = VK_FILTER_LINEAR; si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
            si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            CALL(vkCreateSampler(device, &si, nullptr, &sampler));

            std::ifstream f(path, std::ios::binary | std::ios::ate);
            const auto bytes = f.tellg();
            Require(bytes > 0 && bytes % 4 == 0, "SPIR-V image preview file");
            std::vector<uint32_t> code(static_cast<std::size_t>(bytes) / 4);
            f.seekg(0);
            Require(bool(f.read(reinterpret_cast<char*>(code.data()), bytes)), "read SPIR-V");
            auto mi = Struct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
            mi.codeSize = static_cast<std::size_t>(bytes); mi.pCode = code.data();
            VkShaderModule module = VK_NULL_HANDLE;
            CALL(vkCreateShaderModule(device, &mi, nullptr, &module));
            auto ci = Struct<VkComputePipelineCreateInfo>(VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO);
            ci.layout = pipelineLayout;
            ci.stage = Struct<VkPipelineShaderStageCreateInfo>(VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO);
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT; ci.stage.module = module; ci.stage.pName = entry;
            const auto result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline);
            vkDestroyShaderModule(device, module, nullptr);
            CALL(result);
        }

      public:
        ~ImageFixture()
        {
            if (device) vkDeviceWaitIdle(device);
            if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
            if (sampler) vkDestroySampler(device, sampler, nullptr);
            if (descriptors) vkDestroyDescriptorPool(device, descriptors, nullptr);
            if (pipelineLayout) vkDestroyPipelineLayout(device, pipelineLayout, nullptr);
            if (layout) vkDestroyDescriptorSetLayout(device, layout, nullptr);
            if (pool) vkDestroyCommandPool(device, pool, nullptr);
            if (device) vkDestroyDevice(device, nullptr);
            if (instance) vkDestroyInstance(instance, nullptr);
        }

        void Init(const char* shader,const char* entry="Preview",bool usesSeparateMask=false)
        {
            separateMask = usesSeparateMask;
            auto app = Struct<VkApplicationInfo>(VK_STRUCTURE_TYPE_APPLICATION_INFO);
            app.pApplicationName = "Unified Field RGBA16F preview test";
            app.apiVersion = VK_API_VERSION_1_2;
            auto ci = Struct<VkInstanceCreateInfo>(VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO);
            ci.pApplicationInfo = &app;
            CALL(vkCreateInstance(&ci, nullptr, &instance));
            uint32_t count = 0, family = 0;
            CALL(vkEnumeratePhysicalDevices(instance, &count, nullptr));
            std::vector<VkPhysicalDevice> devices(count);
            CALL(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
            for (const auto candidate : devices)
            {
                VkPhysicalDeviceProperties props{};
                vkGetPhysicalDeviceProperties(candidate, &props);
                if (props.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU || props.apiVersion < VK_API_VERSION_1_2)
                    continue;
                VkFormatProperties fp{};
                vkGetPhysicalDeviceFormatProperties(candidate, Rgba16, &fp);
                constexpr VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT |
                    VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT |
                    VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
                if ((fp.optimalTilingFeatures & needed) != needed)
                    continue;
                uint32_t n = 0;
                vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, nullptr);
                std::vector<VkQueueFamilyProperties> families(n);
                vkGetPhysicalDeviceQueueFamilyProperties(candidate, &n, families.data());
                for (uint32_t i = 0; i < n; ++i)
                    if ((families[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0)
                    {
                        physical = candidate; family = i;
                        std::printf("Software Vulkan image device: %s\n", props.deviceName);
                        break;
                    }
                if (physical) break;
            }
            Require(physical != VK_NULL_HANDLE, "No software CPU device with RGBA16F 3D filtering/2D storage");
            vkGetPhysicalDeviceMemoryProperties(physical, &memory);
            VkPhysicalDeviceFeatures available{}, enabled{};
            vkGetPhysicalDeviceFeatures(physical, &available);
            enabled.shaderStorageImageExtendedFormats = available.shaderStorageImageExtendedFormats;
            const float priority = 1.0f;
            auto qi = Struct<VkDeviceQueueCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO);
            qi.queueCount = 1; qi.queueFamilyIndex = family; qi.pQueuePriorities = &priority;
            auto di = Struct<VkDeviceCreateInfo>(VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO);
            di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &qi; di.pEnabledFeatures = &enabled;
            CALL(vkCreateDevice(physical, &di, nullptr, &device));
            vkGetDeviceQueue(device, family, 0, &queue);
            auto pi = Struct<VkCommandPoolCreateInfo>(VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO);
            pi.queueFamilyIndex = family; pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
            CALL(vkCreateCommandPool(device, &pi, nullptr, &pool));
            auto ai = Struct<VkCommandBufferAllocateInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO);
            ai.commandPool = pool; ai.commandBufferCount = 1; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            CALL(vkAllocateCommandBuffers(device, &ai, &cmd));
            InitPipeline(shader,entry);
        }

        template<class Params, class TextureData>
        std::vector<HalfPixel> Draw(const TextureData& texture, const Params& p,const ExtraUniform* mask=nullptr) const
        {
            Require(separateMask == bool(mask),"fixture mask buffer must match pipeline layout");
            Buffer upload, result, config, maskBuffer;
            TextureAllocation volume, view;
            const auto& n = texture.Layout().nodes;
            const auto w = p.outputSteps[0], h = p.outputSteps[1];
            const std::size_t count = std::size_t(w) * h;
            HostBuffer(upload, texture.Bytes(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
            HostBuffer(result, count * sizeof(HalfPixel), VK_BUFFER_USAGE_TRANSFER_DST_BIT);
            HostBuffer(config, sizeof(p), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
            std::memcpy(upload.data, texture.Texels().data(), texture.Bytes());
            std::memcpy(config.data, &p, sizeof(p));
            Texture(volume, {n[0],n[1],n[2]}, true, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
            Texture(view, {w,h,1}, false, VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_STORAGE_BIT);

            if (mask)
            {
                HostBuffer(maskBuffer,sizeof(*mask),VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT);
                std::memcpy(maskBuffer.data,mask->data(),sizeof(*mask));
            }
            const VkDescriptorBufferInfo uniform{config.handle, 0, config.size};
            const VkDescriptorBufferInfo maskUniform{maskBuffer.handle,0,maskBuffer.size};
            const std::array<VkDescriptorImageInfo,3> images{{
                {VK_NULL_HANDLE, volume.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                {sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED},
                {VK_NULL_HANDLE, view.view, VK_IMAGE_LAYOUT_GENERAL}
            }};
            const std::array<VkDescriptorType,4> kinds{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,
                VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_SAMPLER,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE};
            std::array<VkWriteDescriptorSet,5> writes{};
            for (unsigned i = 0; i < kinds.size(); ++i)
            {
                auto& wr = writes[i];
                wr = Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                wr.dstSet = set; wr.dstBinding = i == 3 ? 4u : i; wr.descriptorCount = 1; wr.descriptorType = kinds[i];
                if (i == 0) wr.pBufferInfo = &uniform;
                else wr.pImageInfo = &images[i-1];
            }
            if (mask)
            {
                auto& wr = writes[4];
                wr = Struct<VkWriteDescriptorSet>(VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET);
                wr.dstSet = set; wr.dstBinding = 3u; wr.descriptorCount = 1;
                wr.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER; wr.pBufferInfo = &maskUniform;
            }
            vkUpdateDescriptorSets(device, mask ? 5u : 4u, writes.data(), 0, nullptr);
            CALL(vkResetCommandBuffer(cmd, 0));
            auto begin = Struct<VkCommandBufferBeginInfo>(VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO);
            begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            CALL(vkBeginCommandBuffer(cmd, &begin));
            Transition(volume, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, VK_ACCESS_TRANSFER_WRITE_BIT);
            auto region = VkBufferImageCopy{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT,0,0,1}, {0,0,0}, volume.extent};
            vkCmdCopyBufferToImage(cmd, upload.handle, volume.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
            Transition(volume, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                       VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                       VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
            Transition(view, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, VK_ACCESS_SHADER_WRITE_BIT);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &set, 0, nullptr);
            vkCmdDispatch(cmd, static_cast<uint32_t>((count + 63) / 64), 1, 1);
            Transition(view, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                       VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT);
            region.imageExtent = view.extent;
            vkCmdCopyImageToBuffer(cmd, view.handle, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, result.handle, 1, &region);
            auto ready = Struct<VkMemoryBarrier>(VK_STRUCTURE_TYPE_MEMORY_BARRIER);
            ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT; ready.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &ready,
                                 0, nullptr, 0, nullptr);
            CALL(vkEndCommandBuffer(cmd));
            auto submit = Struct<VkSubmitInfo>(VK_STRUCTURE_TYPE_SUBMIT_INFO);
            submit.commandBufferCount = 1; submit.pCommandBuffers = &cmd;
            CALL(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
            CALL(vkQueueWaitIdle(queue));
            return {result.As<HalfPixel>(), result.As<HalfPixel>() + count};
        }
    };
}

#ifndef UNIFIED_OPTICAL_IMAGE_ONLY_FIXTURE
int main(int argc, char** argv)
{
    try
    {
        Require(argc == 2, "Pass SPIR-V image fixture entry Preview");
        ImageFixture harness;
        harness.Init(argv[1]);
        O::PackedTexture field;
        Require(O::BakeNebula({}, {24,20,22}, 12, field) == O::Status::Ok, "nebula bake");
        auto p = Parameters(field);
        p.outputSteps = {47,31,64,0};
        p.eyePerspective = {0,0,-90,0};
        p.rightHalfWidth[3] = 55;
        p.upHalfHeight[3] = 38;
        p.forwardDepth[3] = 170;
        double maxImageError = 0;
        unsigned pixelsWithEnergy = 0, nativeChecks = 0;
        const HalfPixel vacuum{0,0,0,0x3c00};
        for (unsigned mode = 0; mode < 5; ++mode)
        {
            p.eyePerspective[3] = mode == 1 ? 1.0f / 90 : 0;
            p.forwardDepth[3] = mode == 2 ? 70 : 170;
            p.shapeEnabled[3] = mode != 3;
            p.shapeEnabled[0] = mode == 4 ? 23u : field.Layout().nodes[0];
            const auto actual = harness.Draw(field, p);
            Require(actual.front() == vacuum, "native corner must be exact vacuum");
            for (unsigned y = 0; y < p.outputSteps[1]; ++y)
                for (unsigned x = 0; x < p.outputSteps[0]; ++x)
                {
                    const auto& raw = actual[y * p.outputSteps[0] + x];
                    const auto expected = Pixel(field, p, x, y);
                    if (expected == D4{0,0,0,1})
                        Require(raw == vacuum, "native preview vacuum or disabled shader unexpectedly changed a pixel");
                    if (raw[0] > 0 && mode == 0) ++pixelsWithEnergy;
                    for (unsigned c = 0; c < 4; ++c)
                    {
                        const double current = O::DecodePositiveHalf(raw[c]);
                        const double error = std::abs(current - expected[c]);
                        maxImageError = (std::max)(maxImageError, error);
                        // Vulkan floating-point format conversion permits
                        // either enclosing value, not necessarily nearest.
                        // Allow one half ULP plus float arithmetic/filtering allowance.
                        int exponent = 0;
                        std::frexp(expected[c], &exponent);
                        const double ulp = expected[c] < 0x1p-14 ? 0x1p-24 : std::ldexp(1.0, exponent - 11);
                        Require(std::isfinite(current) && error <= ulp + 1.5e-5 * (1 + std::abs(expected[c])),
                                "RGBA16F image vs double oracle mode=" + std::to_string(mode) +
                                " x=" + std::to_string(x) + " y=" + std::to_string(y) +
                                " c=" + std::to_string(c) + " half=" + std::to_string(raw[c]) +
                                " GPU=" + std::to_string(current) + " CPU=" + std::to_string(expected[c]) +
                                " error=" + std::to_string(error));
                        ++nativeChecks;
                    }
                }
        }
        Require(pixelsWithEnergy > 300, "preview must visibly render a Nebula");
        std::printf("RGBA16F 3D -> RGBA16F 2D: %u components, %u emissive pixels, max absolute error %.9g\n",
                    nativeChecks, pixelsWithEnergy, maxImageError);
    }
    catch (const std::exception& e)
    {
        std::fprintf(stderr, "native Vulkan optical froxel preview: %s\n", e.what());
        return 1;
    }
}
#endif
