#pragma once
// 評価結果を Vulkan で描いて確かめるための描画器。ImGui の描画も受け持つ
#include "../../source/geometrynodes/geometryoutput.h"
#include "vulkandevice.h"

struct ImDrawData;

namespace GeoTool
{
    struct PreviewCamera
    {
        Float3 Target{0, 0.5f, 0};
        float Distance = 5, Yaw = 0.7f, Pitch = 0.45f, FieldOfView = 0.8f;
        Float3 Position() const;
        // 形状全体が収まる距離にする
        void Frame(const Bounds& box, float margin = 1.0f);
    };

    enum class ShadeMode : uint8_t
    {
        Rendered, Solid, Normal, Attribute, Wire
    };

    struct PreviewSettings
    {
        uint32_t Width = 1280, Height = 800;
        PreviewCamera Camera;
        ShadeMode Mode = ShadeMode::Rendered;
        bool Grid = false, Wire = false, GpuSdfMesh = false; // GpuSdfMesh：SDF を GPU でメッシュ化して描く
        Float3 Sun{0.45f, 0.62f, 0.35f};
        float SunIntensity = 3.6f, Fog = 0, SdfVoxel = 0;
    };

    class PreviewRenderer
    {
      public:
        PreviewRenderer(VulkanDevice& device);
        ~PreviewRenderer();
        // 形状を GPU に置く。Vertices は同じ内容なら使い回す
        void SetScene(const RenderOutput& output);
        const Bounds& SceneBounds() const { return m_Bounds; }
        ImagePtr Render(const PreviewSettings& settings); // 戻り値は次の Render まで有効
        // ImGui を image へ描く
        void RenderUi(ImDrawData* data, Image& target, const Float4& clear);
        uint64_t RegisterTexture(const ImagePtr& image); // ImTextureID
        struct Statistics
        {
            uint32_t Draws = 0, VisibleInstances = 0, TotalInstances = 0;
            size_t VertexBytes = 0, InstanceBytes = 0;
        } Stats;

      private:
        struct Part
        {
            GpuBufferPtr Vertices, Instances, Colors, Visible, Arguments;
            uint32_t VertexCount = 0, InstanceCount = 0;
            Bounds Box;
            Float4 Color;
            float Roughness = 0.6f, Metallic = 0;
            Float3 Emissive;
        };
        VkPipeline Pipeline(const char* vs, const char* ps, VkFormat color, bool depth, bool depthWrite, bool blend, VkSampleCountFlagBits samples, bool wire, bool ui, bool bias = false);
        VulkanDevice& m_Device;
        std::map<std::string, VkPipeline> m_Pipelines;
        std::vector<Part> m_Parts;
        std::map<uint64_t, GpuBufferPtr> m_VertexCache;
        std::shared_ptr<const Sdf> m_Sdf;
        GpuProgram m_SdfProgram;
        std::shared_ptr<const Volume> m_Volume;
        GpuBufferPtr m_Density, m_Empty;
        Bounds m_Bounds;
        ImagePtr m_Color, m_Resolved, m_Depth, m_DepthResolved, m_Shadow;
        std::map<uint64_t, ImagePtr> m_Textures;
        uint64_t m_NextTexture = 1;
    };
}
