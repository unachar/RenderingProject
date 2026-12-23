#include "vulkandevice.h"
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <zlib.h>

namespace GeoTool
{
    void Fail(const char* what, int code)
    {
        std::fprintf(stderr, "Vulkan error %d: %s\n", code, what);
        std::exit(2);
    }
    Buffer::~Buffer()
    {
        vkDestroyBuffer(Device, Handle, nullptr), vkFreeMemory(Device, Memory, nullptr);
    }
    Image::~Image()
    {
        vkDestroyImageView(Device, Raw, nullptr), vkDestroyImageView(Device, View, nullptr), vkDestroyImage(Device, Handle, nullptr), vkFreeMemory(Device, Memory, nullptr);
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL VulkanDevice::OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user)
    {
        if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT && ++static_cast<VulkanDevice*>(user)->m_ValidationErrors <= 5)
            std::fprintf(stderr, "validation: %s\n", data->pMessage);
        return VK_FALSE;
    }

    VulkanDevice::VulkanDevice(std::string shaderDirectory) : m_ShaderDirectory(std::move(shaderDirectory))
    {
        VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        app.apiVersion = VK_API_VERSION_1_3;
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> layers(count);
        vkEnumerateInstanceLayerProperties(&count, layers.data());
        const char* validation = "VK_LAYER_KHRONOS_validation";
        const bool hasValidation = std::getenv("GEO_NO_VALIDATION") == nullptr && std::any_of(layers.begin(), layers.end(), [&](const auto& l) { return !std::strcmp(l.layerName, validation); });
        const char* extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
        VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        ii.pApplicationInfo = &app;
        ii.enabledLayerCount = hasValidation, ii.ppEnabledLayerNames = &validation;
        ii.enabledExtensionCount = hasValidation, ii.ppEnabledExtensionNames = &extension;
        VK(vkCreateInstance(&ii, nullptr, &m_Instance));
        if (hasValidation)
        {
            VkDebugUtilsMessengerCreateInfoEXT mi{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
            mi.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            mi.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            mi.pfnUserCallback = OnMessage, mi.pUserData = this;
            reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_Instance, "vkCreateDebugUtilsMessengerEXT"))(m_Instance, &mi, nullptr, &m_Messenger);
        }
        count = 1;
        vkEnumeratePhysicalDevices(m_Instance, &count, &m_Physical);
        if (!m_Physical)
            Fail("no Vulkan device", 0);
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(m_Physical, &properties);
        m_Name = properties.deviceName;
        vkGetPhysicalDeviceMemoryProperties(m_Physical, &m_Memory);
        const float priority = 1;
        VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qi.queueCount = 1, qi.pQueuePriorities = &priority;
        VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
        f13.dynamicRendering = f13.synchronization2 = VK_TRUE;
        VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &f13};
        f12.scalarBlockLayout = f12.descriptorBindingPartiallyBound = f12.descriptorIndexing = VK_TRUE;
        VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
        f2.features.fillModeNonSolid = VK_TRUE;
        f2.features.vertexPipelineStoresAndAtomics = f2.features.fragmentStoresAndAtomics = VK_TRUE;
        VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f2};
        di.queueCreateInfoCount = 1, di.pQueueCreateInfos = &qi;
        VK(vkCreateDevice(m_Physical, &di, nullptr, &m_Device));
        vkGetDeviceQueue(m_Device, 0, 0, &m_Queue);
        VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        VK(vkCreateCommandPool(m_Device, &pi, nullptr, &m_Pool));
        VkCommandBufferAllocateInfo ci{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ci.commandPool = m_Pool, ci.commandBufferCount = 1;
        VK(vkAllocateCommandBuffers(m_Device, &ci, &m_Commands));
        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        VK(vkCreateFence(m_Device, &fi, nullptr, &m_Fence));

        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        VK(vkCreateSampler(m_Device, &si, nullptr, &m_Sampler));

        std::vector<VkDescriptorSetLayoutBinding> bindings;
        for (uint32_t b = 0; b < 32; ++b)
            bindings.push_back({b, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr});
        bindings.push_back({32, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr});
        for (uint32_t b = 40; b < 44; ++b)
            bindings.push_back({b, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_ALL, nullptr});
        bindings.push_back({48, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_ALL, nullptr});
        std::vector<VkDescriptorBindingFlags> flags(bindings.size(), VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);
        VkDescriptorSetLayoutBindingFlagsCreateInfo bf{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
        bf.bindingCount = uint32_t(flags.size()), bf.pBindingFlags = flags.data();
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &bf};
        li.bindingCount = uint32_t(bindings.size()), li.pBindings = bindings.data();
        VK(vkCreateDescriptorSetLayout(m_Device, &li, nullptr, &m_SetLayout));
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount = 1, pl.pSetLayouts = &m_SetLayout;
        VK(vkCreatePipelineLayout(m_Device, &pl, nullptr, &m_Layout));
    }

    VulkanDevice::~VulkanDevice()
    {
        if (m_Recording)
            Submit();
        vkDeviceWaitIdle(m_Device);
        m_InFlight.clear();
        for (const auto& [name, module] : m_Shaders)
            vkDestroyShaderModule(m_Device, module, nullptr);
        for (VkPipeline p : m_Kernels)
            vkDestroyPipeline(m_Device, p, nullptr);
        for (VkDescriptorPool p : m_Pools)
            vkDestroyDescriptorPool(m_Device, p, nullptr);
        vkDestroySampler(m_Device, m_Sampler, nullptr);
        vkDestroyPipelineLayout(m_Device, m_Layout, nullptr), vkDestroyDescriptorSetLayout(m_Device, m_SetLayout, nullptr);
        vkDestroyFence(m_Device, m_Fence, nullptr), vkDestroyCommandPool(m_Device, m_Pool, nullptr), vkDestroyDevice(m_Device, nullptr);
        if (m_Messenger)
            reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(m_Instance, "vkDestroyDebugUtilsMessengerEXT"))(m_Instance, m_Messenger, nullptr);
        vkDestroyInstance(m_Instance, nullptr);
    }

    uint32_t VulkanDevice::MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const
    {
        for (uint32_t i = 0; i < m_Memory.memoryTypeCount; ++i)
            if (bits >> i & 1 && (m_Memory.memoryTypes[i].propertyFlags & flags) == flags)
                return i;
        Fail("memory type", 0);
        return 0;
    }

    GpuBufferPtr VulkanDevice::CreateBuffer(size_t bytes, uint32_t stride, const void* data)
    {
        auto b = std::make_shared<Buffer>();
        b->Device = m_Device, b->Bytes = (std::max)(bytes, size_t{16}), b->Stride = stride;
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = b->Bytes;
        bi.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        VK(vkCreateBuffer(m_Device, &bi, nullptr, &b->Handle));
        VkMemoryRequirements r;
        vkGetBufferMemoryRequirements(m_Device, b->Handle, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = r.size, ai.memoryTypeIndex = MemoryType(r.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        VK(vkAllocateMemory(m_Device, &ai, nullptr, &b->Memory));
        VK(vkBindBufferMemory(m_Device, b->Handle, b->Memory, 0));
        VK(vkMapMemory(m_Device, b->Memory, 0, VK_WHOLE_SIZE, 0, &b->Mapped));
        std::memset(b->Mapped, 0, b->Bytes);
        if (data)
            std::memcpy(b->Mapped, data, bytes);
        return b;
    }

    VkCommandBuffer VulkanDevice::Commands()
    {
        if (!m_Recording)
        {
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
            bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
            VK(vkBeginCommandBuffer(m_Commands, &bi));
            m_Recording = true;
        }
        return m_Commands;
    }

    void VulkanDevice::Submit()
    {
        if (!m_Recording)
            return;
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(m_Commands, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        VK(vkEndCommandBuffer(m_Commands));
        VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        si.commandBufferCount = 1, si.pCommandBuffers = &m_Commands;
        VK(vkQueueSubmit(m_Queue, 1, &si, m_Fence));
        VK(vkWaitForFences(m_Device, 1, &m_Fence, VK_TRUE, UINT64_MAX));
        VK(vkResetFences(m_Device, 1, &m_Fence));
        m_Recording = false;
        m_InFlight.clear();
        for (VkDescriptorPool p : m_Pools)
            vkResetDescriptorPool(m_Device, p, 0);
        m_PoolUsed = 0;
    }

    VkShaderModule VulkanDevice::Shader(const std::string& name)
    {
        VkShaderModule& module = m_Shaders[name];
        if (!module)
        {
            std::ifstream in(m_ShaderDirectory + "/" + name + ".spv", std::ios::binary | std::ios::ate);
            if (!in)
                Fail(("missing shader " + name).c_str(), 0);
            std::vector<uint32_t> code(static_cast<size_t>(in.tellg()) / 4);
            in.seekg(0);
            in.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(code.size() * 4));
            VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
            mi.codeSize = code.size() * 4, mi.pCode = code.data();
            VK(vkCreateShaderModule(m_Device, &mi, nullptr, &module));
        }
        return module;
    }

    VkDescriptorSet VulkanDevice::Bind(const std::vector<std::pair<uint32_t, GpuBufferPtr>>& buffers, const void* constants, uint32_t constantBytes, const std::vector<std::pair<uint32_t, Image*>>& images, bool raw)
    {
        constexpr uint32_t kSets = 256;
        if (m_PoolUsed / kSets >= m_Pools.size())
        {
            const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kSets * 32}, {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kSets}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kSets * 4}, {VK_DESCRIPTOR_TYPE_SAMPLER, kSets}};
            VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
            pi.maxSets = kSets, pi.poolSizeCount = 4, pi.pPoolSizes = sizes;
            m_Pools.emplace_back();
            VK(vkCreateDescriptorPool(m_Device, &pi, nullptr, &m_Pools.back()));
        }
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = m_Pools[m_PoolUsed++ / kSets], ai.descriptorSetCount = 1, ai.pSetLayouts = &m_SetLayout;
        VkDescriptorSet set;
        VK(vkAllocateDescriptorSets(m_Device, &ai, &set));
        std::vector<VkDescriptorBufferInfo> infos;
        std::vector<VkDescriptorImageInfo> imageInfos;
        std::vector<VkWriteDescriptorSet> writes;
        infos.reserve(buffers.size() + 1), imageInfos.reserve(images.size() + 1);
        const auto write = [&](uint32_t binding, VkDescriptorType type) -> VkWriteDescriptorSet& {
            VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
            w.dstSet = set, w.dstBinding = binding, w.descriptorCount = 1, w.descriptorType = type;
            writes.push_back(w);
            return writes.back();
        };
        for (const auto& [binding, buffer] : buffers)
        {
            infos.push_back({static_cast<Buffer&>(*buffer).Handle, 0, VK_WHOLE_SIZE});
            write(binding, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &infos.back();
            m_InFlight.push_back(buffer);
        }
        if (constantBytes)
        {
            const auto uniform = CreateBuffer((constantBytes + 15) & ~15u, 16);
            std::memcpy(static_cast<Buffer&>(*uniform).Mapped, constants, constantBytes);
            infos.push_back({static_cast<Buffer&>(*uniform).Handle, 0, VK_WHOLE_SIZE});
            write(32, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &infos.back();
            m_InFlight.push_back(uniform);
        }
        for (const auto& [binding, image] : images)
        {
            imageInfos.push_back({nullptr, raw && image->Raw ? image->Raw : image->View, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            write(binding, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &imageInfos.back();
        }
        imageInfos.push_back({m_Sampler, nullptr, VK_IMAGE_LAYOUT_UNDEFINED});
        write(48, VK_DESCRIPTOR_TYPE_SAMPLER).pImageInfo = &imageInfos.back();
        vkUpdateDescriptorSets(m_Device, uint32_t(writes.size()), writes.data(), 0, nullptr);
        return set;
    }

    bool VulkanDevice::Dispatch(GpuKernel kernel, const std::vector<GpuBufferPtr>& srvs, const std::vector<GpuBufferPtr>& uavs, const void* constants, uint32_t constantBytes, uint32_t x, uint32_t y, uint32_t z)
    {
        const auto& info = KernelInfo(kernel);
        if (srvs.size() != info.Srvs || uavs.size() != info.Uavs || x > 65535 || y > 65535 || z > 65535)
            Fail(("bad dispatch of " + std::string(info.File)).c_str(), 0);
        VkPipeline& pipeline = m_Kernels[size_t(kernel)];
        if (!pipeline)
        {
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, Shader(info.File), "main", nullptr};
            ci.layout = m_Layout;
            VK(vkCreateComputePipelines(m_Device, nullptr, 1, &ci, nullptr, &pipeline));
        }
        std::vector<std::pair<uint32_t, GpuBufferPtr>> buffers;
        for (uint32_t i = 0; i < srvs.size(); ++i)
            buffers.emplace_back(i, srvs[i]);
        for (uint32_t i = 0; i < uavs.size(); ++i)
            buffers.emplace_back(16 + i, uavs[i]);
        const VkDescriptorSet set = Bind(buffers, constants, constantBytes);
        const VkCommandBuffer cb = Commands();
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, m_Layout, 0, 1, &set, 0, nullptr);
        vkCmdDispatch(cb, x, y, z);
        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);
        ++DispatchCount;
        return true;
    }

    bool VulkanDevice::Read(const GpuBufferPtr& buffer, size_t offset, size_t bytes, void* out)
    {
        Submit();
        std::memcpy(out, static_cast<const char*>(static_cast<Buffer&>(*buffer).Mapped) + offset, bytes);
        return true;
    }

    ImagePtr VulkanDevice::CreateImage(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples, const void* pixels)
    {
        auto image = std::make_shared<Image>();
        image->Device = m_Device, image->Width = width, image->Height = height, image->Format = format;
        image->Aspect = format == VK_FORMAT_D32_SFLOAT ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType = VK_IMAGE_TYPE_2D, ii.format = format, ii.extent = {width, height, 1}, ii.mipLevels = ii.arrayLayers = 1, ii.samples = samples;
        const bool srgb = format == VK_FORMAT_R8G8B8A8_SRGB && samples == VK_SAMPLE_COUNT_1_BIT;
        ii.flags = srgb ? VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT : 0;
        ii.usage = usage | (pixels ? VK_IMAGE_USAGE_TRANSFER_DST_BIT : 0);
        VK(vkCreateImage(m_Device, &ii, nullptr, &image->Handle));
        VkMemoryRequirements r;
        vkGetImageMemoryRequirements(m_Device, image->Handle, &r);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = r.size, ai.memoryTypeIndex = MemoryType(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        VK(vkAllocateMemory(m_Device, &ai, nullptr, &image->Memory));
        VK(vkBindImageMemory(m_Device, image->Handle, image->Memory, 0));
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = image->Handle, vi.viewType = VK_IMAGE_VIEW_TYPE_2D, vi.format = format, vi.subresourceRange = {image->Aspect, 0, 1, 0, 1};
        VK(vkCreateImageView(m_Device, &vi, nullptr, &image->View));
        vi.format = VK_FORMAT_R8G8B8A8_UNORM;
        if (srgb)
            VK(vkCreateImageView(m_Device, &vi, nullptr, &image->Raw));
        if (pixels)
        {
            const auto staging = CreateBuffer(size_t(width) * height * 4, 4, pixels);
            Transition(*image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
            VkBufferImageCopy copy{};
            copy.imageSubresource = {image->Aspect, 0, 0, 1}, copy.imageExtent = {width, height, 1};
            vkCmdCopyBufferToImage(Commands(), static_cast<Buffer&>(*staging).Handle, image->Handle, image->Layout, 1, &copy);
            Transition(*image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            m_InFlight.push_back(staging);
        }
        return image;
    }

    void VulkanDevice::Transition(Image& image, VkImageLayout layout)
    {
        if (image.Layout == layout)
            return;
        VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
        b.oldLayout = image.Layout, b.newLayout = layout, b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image.Handle, b.subresourceRange = {image.Aspect, 0, 1, 0, 1};
        vkCmdPipelineBarrier(Commands(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        image.Layout = layout;
    }

    std::vector<uint8_t> VulkanDevice::ReadImage(Image& image)
    {
        const size_t bytes = size_t(image.Width) * image.Height * 4;
        const auto buffer = CreateBuffer(bytes, 4);
        Transition(image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {image.Aspect, 0, 0, 1}, copy.imageExtent = {image.Width, image.Height, 1};
        vkCmdCopyImageToBuffer(Commands(), image.Handle, image.Layout, static_cast<Buffer&>(*buffer).Handle, 1, &copy);
        std::vector<uint8_t> out(bytes);
        Read(buffer, 0, bytes, out.data());
        return out;
    }

    bool SavePng(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba)
    {
        std::vector<uint8_t> raw;
        raw.reserve((size_t(width) * 3 + 1) * height);
        for (uint32_t y = 0; y < height; ++y)
        {
            raw.push_back(1); // Sub フィルター
            const uint8_t* row = rgba + size_t(y) * width * 4;
            for (uint32_t x = 0; x < width; ++x)
                for (int c = 0; c < 3; ++c)
                    raw.push_back(static_cast<uint8_t>(row[x * 4 + c] - (x ? row[x * 4 - 4 + c] : 0)));
        }
        uLongf size = compressBound(raw.size());
        std::vector<uint8_t> packed(size);
        if (compress2(packed.data(), &size, raw.data(), raw.size(), 6) != Z_OK)
            return false;
        std::ofstream out(path, std::ios::binary);
        const uint8_t signature[] = {137, 80, 78, 71, 13, 10, 26, 10};
        out.write(reinterpret_cast<const char*>(signature), 8);
        const auto big = [](uint32_t v) { return std::array<uint8_t, 4>{uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)}; };
        const auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
            std::vector<uint8_t> body(type, type + 4);
            body.insert(body.end(), data.begin(), data.end());
            const auto n = big(uint32_t(data.size())), crc = big(uint32_t(crc32(0, body.data(), uInt(body.size()))));
            out.write(reinterpret_cast<const char*>(n.data()), 4), out.write(reinterpret_cast<const char*>(body.data()), std::streamsize(body.size())), out.write(reinterpret_cast<const char*>(crc.data()), 4);
        };
        const auto w = big(width), h = big(height);
        chunk("IHDR", {w[0], w[1], w[2], w[3], h[0], h[1], h[2], h[3], 8, 2, 0, 0, 0});
        packed.resize(size);
        chunk("IDAT", packed), chunk("IEND", {});
        return static_cast<bool>(out);
    }
}
