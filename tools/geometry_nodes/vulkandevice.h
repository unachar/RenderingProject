#pragma once
// 検証用の Vulkan 実装。Compute（GpuDevice）と、オフスクリーンの描画・PNG 保存を持つ。ウィンドウは作らない
#include "../../source/geometrynodes/geometrygpu.h"
#include <map>
#include <vulkan/vulkan.h>

namespace GeoTool
{
    using namespace GeoNodes;

    void Fail(const char* what, int code);
#define VK(call)                                 \
    do                                           \
    {                                            \
        const VkResult vkResult = (call);        \
        if (vkResult != VK_SUCCESS)              \
            GeoTool::Fail(#call, int(vkResult)); \
    } while (0)

    struct Buffer final : GpuBuffer
    {
        VkDevice Device = nullptr;
        VkBuffer Handle = nullptr;
        VkDeviceMemory Memory = nullptr;
        void* Mapped = nullptr;
        ~Buffer() override;
    };
    using BufferPtr = std::shared_ptr<Buffer>;

    struct Image
    {
        VkDevice Device = nullptr;
        VkImage Handle = nullptr;
        VkImageView View = nullptr;
        VkImageView Raw = nullptr; // sRGB 画像を変換せずに読むビュー（UI への貼り付け用）
        VkDeviceMemory Memory = nullptr;
        VkFormat Format = VK_FORMAT_UNDEFINED;
        uint32_t Width = 0, Height = 0;
        VkImageLayout Layout = VK_IMAGE_LAYOUT_UNDEFINED;
        VkImageAspectFlags Aspect = VK_IMAGE_ASPECT_COLOR_BIT;
        ~Image();
    };
    using ImagePtr = std::shared_ptr<Image>;

    class VulkanDevice final : public GpuDevice
    {
      public:
        explicit VulkanDevice(std::string shaderDirectory);
        ~VulkanDevice() override;

        GpuBufferPtr CreateBuffer(size_t bytes, uint32_t stride, const void* data = nullptr) override;
        bool Dispatch(GpuKernel kernel, const std::vector<GpuBufferPtr>& srvs, const std::vector<GpuBufferPtr>& uavs, const void* constants, uint32_t constantBytes,
                      uint32_t x, uint32_t y, uint32_t z) override;
        bool Read(const GpuBufferPtr& buffer, size_t offset, size_t bytes, void* out) override;
        size_t MemoryBudget() const override { return 512u << 20; }

        // ---- 描画用
        VkCommandBuffer Commands(); // 記録中のコマンドバッファー（無ければ始める）
        void Submit();              // 実行して待つ
        ImagePtr CreateImage(uint32_t width, uint32_t height, VkFormat format, VkImageUsageFlags usage, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, const void* pixels = nullptr);
        void Transition(Image& image, VkImageLayout layout);
        std::vector<uint8_t> ReadImage(Image& image);
        VkShaderModule Shader(const std::string& name);
        // 共通の並び：0〜31 = ストレージバッファー、32 = 定数、40〜47 = 画像
        VkDescriptorSet Bind(const std::vector<std::pair<uint32_t, GpuBufferPtr>>& buffers, const void* constants, uint32_t constantBytes, const std::vector<std::pair<uint32_t, Image*>>& images = {}, bool raw = false);
        VkPipelineLayout Layout() const { return m_Layout; }
        VkDevice Handle() const { return m_Device; }
        const std::string& Name() const { return m_Name; }
        int ValidationErrors() const { return m_ValidationErrors; }
        uint64_t DispatchCount = 0;

      private:
        uint32_t MemoryType(uint32_t bits, VkMemoryPropertyFlags flags) const;
        static VKAPI_ATTR VkBool32 VKAPI_CALL OnMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void* user);
        std::string m_ShaderDirectory, m_Name;
        VkInstance m_Instance = nullptr;
        VkDebugUtilsMessengerEXT m_Messenger = nullptr;
        VkPhysicalDevice m_Physical = nullptr;
        VkDevice m_Device = nullptr;
        VkQueue m_Queue = nullptr;
        VkCommandPool m_Pool = nullptr;
        VkCommandBuffer m_Commands = nullptr;
        VkFence m_Fence = nullptr;
        bool m_Recording = false;
        VkDescriptorSetLayout m_SetLayout = nullptr;
        VkPipelineLayout m_Layout = nullptr;
        std::vector<VkDescriptorPool> m_Pools;
        uint32_t m_PoolUsed = 0;
        VkSampler m_Sampler = nullptr;
        std::array<VkPipeline, static_cast<size_t>(GpuKernel::Count)> m_Kernels{};
        std::map<std::string, VkShaderModule> m_Shaders;
        std::vector<std::shared_ptr<void>> m_InFlight; // 実行が終わるまで保持する資源
        VkPhysicalDeviceMemoryProperties m_Memory{};
        int m_ValidationErrors = 0;
    };

    bool SavePng(const std::string& path, uint32_t width, uint32_t height, const uint8_t* rgba);
}
