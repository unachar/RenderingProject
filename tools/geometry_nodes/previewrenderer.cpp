#include "previewrenderer.h"
#ifdef GEO_TOOL_IMGUI
#include <imgui.h>
#endif

namespace GeoTool
{
    namespace
    {
        struct SceneConstants // preview.hlsl の Constants と同じ並び
        {
            float ViewProjection[16], InverseViewProjection[16], LightViewProjection[16];
            Float3 Camera;
            float Time = 0;
            Float3 Sun;
            float SunIntensity = 0;
            Float4 BaseColor;
            Float3 Emissive;
            float Roughness = 0;
            float Metallic = 0;
            uint32_t HasColors = 0, HasVisible = 0, Mode = 0;
            Float3 BoxMin;
            float StepScale = 1;
            Float3 BoxMax;
            uint32_t Instructions = 0;
            uint32_t Output0 = 0;
            float SceneRadius = 1, ShadowTexel = 0, FogDensity = 0;
            Float3 VolumeOrigin;
            float VolumeVoxel = 1;
            int32_t VolumeSize[3]{};
            uint32_t Selected = 0;
            Float2 UiScale, Viewport;
        };
        static_assert(sizeof(SceneConstants) == 368);

        void Multiply(const float* a, const float* b, float* out)
        {
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                {
                    float s = 0;
                    for (int k = 0; k < 4; ++k)
                        s += a[i * 4 + k] * b[k * 4 + j];
                    out[i * 4 + j] = s;
                }
        }
        bool Invert(const float* m, float* out) // 掃き出し法
        {
            double a[4][8]{};
            for (int i = 0; i < 4; ++i)
            {
                for (int j = 0; j < 4; ++j)
                    a[i][j] = m[i * 4 + j];
                a[i][4 + i] = 1;
            }
            for (int c = 0; c < 4; ++c)
            {
                int pivot = c;
                for (int r = c + 1; r < 4; ++r)
                    if (std::fabs(a[r][c]) > std::fabs(a[pivot][c]))
                        pivot = r;
                std::swap(a[c], a[pivot]);
                if (std::fabs(a[c][c]) < 1e-20)
                    return false;
                const double inverse = 1 / a[c][c];
                for (double& v : a[c])
                    v *= inverse;
                for (int r = 0; r < 4; ++r)
                    if (r != c)
                        for (int k = 7; k >= 0; --k)
                            a[r][k] -= a[r][c] * a[c][k];
            }
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                    out[i * 4 + j] = float(a[i][4 + j]);
            return true;
        }
        void LookAt(const Float3& eye, const Float3& target, float* m) // 左手系・行ベクトル（エンジンと同じ）
        {
            const Float3 z = Normalize(target - eye, {0, 0, 1}), x = Normalize(Cross(std::fabs(z.y) > 0.999f ? Float3{0, 0, 1} : Float3{0, 1, 0}, z)), y = Cross(z, x);
            const float v[16] = {x.x, y.x, z.x, 0, x.y, y.y, z.y, 0, x.z, y.z, z.z, 0, -Dot(x, eye), -Dot(y, eye), -Dot(z, eye), 1};
            std::copy(v, v + 16, m);
        }
    }

    Float3 PreviewCamera::Position() const
    {
        return Target + Float3{std::cos(Pitch) * std::sin(Yaw), std::sin(Pitch), -std::cos(Pitch) * std::cos(Yaw)} * Distance;
    }
    void PreviewCamera::Frame(const Bounds& box, float margin)
    {
        if (!box.Valid())
            return;
        Target = box.Center();
        Distance = (std::max)(Length(box.Size()) * 0.5f / std::sin(FieldOfView * 0.5f) * margin, 0.05f);
    }

    PreviewRenderer::PreviewRenderer(VulkanDevice& device) : m_Device(device) { m_Empty = device.CreateBuffer(80, 16); }
    PreviewRenderer::~PreviewRenderer()
    {
        m_Device.Submit();
        for (const auto& [key, p] : m_Pipelines)
            vkDestroyPipeline(m_Device.Handle(), p, nullptr);
    }

    void PreviewRenderer::SetScene(const RenderOutput& output)
    {
        m_Device.Submit();
        m_Parts.clear(), m_Bounds = {}, Stats = {};
        std::map<uint64_t, GpuBufferPtr> kept;
        for (const auto& p : output.Parts)
        {
            if (p.Vertices.empty() || p.Transforms.empty())
                continue;
            Part part;
            GpuBufferPtr& vertices = kept[p.GeometryHash];
            if (!vertices)
            {
                const auto old = m_VertexCache.find(p.GeometryHash);
                vertices = old != m_VertexCache.end() && old->second->Bytes == p.Vertices.size() * 48 ? old->second : m_Device.CreateBuffer(p.Vertices.size() * 48, 4, p.Vertices.data());
            }
            part.Vertices = vertices, part.VertexCount = uint32_t(p.Vertices.size()), part.Box = p.Box;
            const GpuInstances instances = UploadInstances(m_Device, p.Transforms);
            part.Instances = instances.Data, part.InstanceCount = instances.Count;
            if (p.Colors.size() == p.Transforms.size())
                part.Colors = m_Device.CreateBuffer(p.Colors.size() * 16, 16, p.Colors.data());
            if (part.InstanceCount > 32)
                part.Visible = m_Device.CreateBuffer(size_t(part.InstanceCount) * 4, 4), part.Arguments = m_Device.CreateBuffer(16, 4);
            const BuiltinMaterial* material = FindBuiltinMaterial(p.Material);
            if (!material)
                material = &BuiltinMaterials()[0];
            part.Color = material->Color, part.Roughness = material->Roughness, part.Metallic = material->Metallic, part.Emissive = material->Emissive * material->EmissiveIntensity;
            for (const auto& t : p.Transforms)
                m_Bounds.Add(p.Box.Transformed(t));
            Stats.VertexBytes += p.Vertices.size() * 48, Stats.InstanceBytes += size_t(instances.Count) * 80;
            m_Parts.push_back(std::move(part));
        }
        m_VertexCache = std::move(kept);
        m_Sdf = output.SdfData, m_SdfProgram = {};
        if (m_Sdf)
        {
            if (!UploadProgram(m_Device, CompileSdf(m_Sdf->Root), m_SdfProgram))
                m_Sdf.reset();
            else
                m_Bounds.Add(m_Sdf->Box);
        }
        m_Volume = output.VolumeData, m_Density.reset();
        if (m_Volume && m_Volume->Count())
            m_Density = m_Device.CreateBuffer(m_Volume->Count() * 4, 4, m_Volume->Values.Get().data()), m_Bounds.Add(m_Volume->Box());
        else
            m_Volume.reset();
    }

    VkPipeline PreviewRenderer::Pipeline(const char* vs, const char* ps, VkFormat color, bool depth, bool depthWrite, bool blend, VkSampleCountFlagBits samples, bool wire, bool ui, bool bias)
    {
        const std::string key = std::string(vs) + "|" + (ps ? ps : "") + "|" + std::to_string(color) + (depth ? "d" : "") + (depthWrite ? "w" : "") + (blend ? "b" : "") + std::to_string(samples) + (wire ? "L" : "") + (bias ? "s" : "");
        VkPipeline& pipeline = m_Pipelines[key];
        if (pipeline)
            return pipeline;
        std::vector<VkPipelineShaderStageCreateInfo> stages{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, m_Device.Shader(vs), vs, nullptr}};
        if (ps)
            stages.push_back({VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, m_Device.Shader(ps), ps, nullptr});
        const VkVertexInputBindingDescription binding{0, 20, VK_VERTEX_INPUT_RATE_VERTEX};
        const VkVertexInputAttributeDescription attributes[] = {{0, 0, VK_FORMAT_R32G32_SFLOAT, 0}, {1, 0, VK_FORMAT_R32G32_SFLOAT, 8}, {2, 0, VK_FORMAT_R8G8B8A8_UNORM, 16}};
        VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
        if (ui)
            vi.vertexBindingDescriptionCount = 1, vi.pVertexBindingDescriptions = &binding, vi.vertexAttributeDescriptionCount = 3, vi.pVertexAttributeDescriptions = attributes;
        VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
        vp.viewportCount = vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
        rs.polygonMode = wire ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1, rs.frontFace = VK_FRONT_FACE_CLOCKWISE; // D3D と同じ表裏
        if (wire)
            rs.depthBiasEnable = VK_TRUE, rs.depthBiasConstantFactor = -2, rs.depthBiasSlopeFactor = -1;
        if (bias)
            rs.depthBiasEnable = VK_TRUE, rs.depthBiasConstantFactor = 2, rs.depthBiasSlopeFactor = 2;
        VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
        ms.rasterizationSamples = samples;
        VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
        ds.depthTestEnable = depth, ds.depthWriteEnable = depthWrite, ds.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        VkPipelineColorBlendAttachmentState cb{};
        cb.colorWriteMask = 15, cb.blendEnable = blend;
        cb.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA, cb.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, cb.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE, cb.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
        bs.attachmentCount = color != VK_FORMAT_UNDEFINED, bs.pAttachments = &cb;
        const VkDynamicState dynamics[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
        dy.dynamicStateCount = 2, dy.pDynamicStates = dynamics;
        VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
        ri.colorAttachmentCount = color != VK_FORMAT_UNDEFINED, ri.pColorAttachmentFormats = &color, ri.depthAttachmentFormat = depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED;
        VkGraphicsPipelineCreateInfo pi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
        pi.stageCount = uint32_t(stages.size()), pi.pStages = stages.data(), pi.pVertexInputState = &vi, pi.pInputAssemblyState = &ia, pi.pViewportState = &vp, pi.pRasterizationState = &rs;
        pi.pMultisampleState = &ms, pi.pDepthStencilState = &ds, pi.pColorBlendState = &bs, pi.pDynamicState = &dy, pi.layout = m_Device.Layout();
        VK(vkCreateGraphicsPipelines(m_Device.Handle(), nullptr, 1, &pi, nullptr, &pipeline));
        return pipeline;
    }

    ImagePtr PreviewRenderer::Render(const PreviewSettings& settings)
    {
        constexpr VkSampleCountFlagBits kSamples = VK_SAMPLE_COUNT_4_BIT;
        constexpr uint32_t kShadowSize = 2048;
        const uint32_t w = (std::max)(settings.Width, 16u), h = (std::max)(settings.Height, 16u);
        if (!m_Color || m_Color->Width != w || m_Color->Height != h)
        {
            m_Device.Submit();
            m_Color = m_Device.CreateImage(w, h, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, kSamples);
            m_Resolved = m_Device.CreateImage(w, h, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
            m_Depth = m_Device.CreateImage(w, h, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, kSamples);
            m_DepthResolved = m_Device.CreateImage(w, h, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);
        }
        if (!m_Shadow)
            m_Shadow = m_Device.CreateImage(kShadowSize, kShadowSize, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT);

        SceneConstants c;
        const Float3 eye = settings.Camera.Position(), center = m_Bounds.Valid() ? m_Bounds.Center() : Float3{};
        const float radius = m_Bounds.Valid() ? (std::max)(Length(m_Bounds.Size()) * 0.5f, 0.01f) : 1;
        float view[16], light[16];
        LookAt(eye, settings.Camera.Target, view);
        const float f = 1 / std::tan(settings.Camera.FieldOfView * 0.5f), far = (Length(eye - center) + radius) * 4 + 1, near = (std::max)((std::min)(settings.Camera.Distance * 0.01f, 0.1f * radius), far * 1e-5f);
        const float projection[16] = {f * float(h) / float(w), 0, 0, 0, 0, f, 0, 0, 0, 0, far / (far - near), 1, 0, 0, -near * far / (far - near), 0};
        Multiply(view, projection, c.ViewProjection), Invert(c.ViewProjection, c.InverseViewProjection);
        c.Sun = Normalize(settings.Sun);
        LookAt(center + c.Sun * radius * 2, center, light);
        const float ortho[16] = {1 / radius, 0, 0, 0, 0, 1 / radius, 0, 0, 0, 0, 1 / (radius * 4), 0, 0, 0, 0, 1};
        Multiply(light, ortho, c.LightViewProjection);
        c.Camera = eye, c.SunIntensity = settings.SunIntensity, c.SceneRadius = radius, c.ShadowTexel = 1.0f / kShadowSize, c.FogDensity = settings.Fog;
        c.Viewport = {float(w), float(h)};

        const VkCommandBuffer cb = m_Device.Commands();
        // ---- インスタンスのカリング（GPU）
        Stats.Draws = Stats.TotalInstances = Stats.VisibleInstances = 0;
        for (auto& p : m_Parts)
        {
            Stats.TotalInstances += p.InstanceCount;
            if (!p.Visible)
                continue;
            struct
            {
                Float4 Planes[6];
                Float3 Center;
                float Radius;
                Float3 Camera;
                float MinimumPixels;
                uint32_t Count, First, Capacity;
                float PixelScale;
            } k{};
            const float* m = c.ViewProjection;
            const auto column = [&](int i) { return Float4{m[i], m[4 + i], m[8 + i], m[12 + i]}; };
            const Float4 x = column(0), y = column(1), z = column(2), q = column(3);
            const Float4 planes[6] = {q + x, q + x * -1, q + y, q + y * -1, z, q + z * -1};
            for (int i = 0; i < 6; ++i)
                k.Planes[i] = planes[i] * (1 / Length({planes[i].x, planes[i].y, planes[i].z}));
            k.Center = p.Box.Center(), k.Radius = Length(p.Box.Size()) * 0.5f, k.Camera = eye, k.MinimumPixels = 0.4f, k.Count = k.Capacity = p.InstanceCount, k.PixelScale = float(h) * f * 0.5f;
            const uint32_t arguments[4] = {p.VertexCount, 0, 0, 0};
            m_Device.Submit(); // 引数バッファーはホストから書く
            std::memcpy(static_cast<Buffer&>(*p.Arguments).Mapped, arguments, 16);
            m_Device.Dispatch(GpuKernel::Cull, {p.Instances}, {p.Visible, p.Arguments}, &k, sizeof(k), (p.InstanceCount + 63) / 64, 1, 1);
        }
        m_Device.Commands();
        const auto drawParts = [&](bool shadow, uint32_t mode, VkPipeline pipeline, bool solid) {
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            for (const auto& p : m_Parts)
            {
                SceneConstants d = c;
                d.Mode = mode, d.BaseColor = mode == 2 ? Float4{0.02f, 0.02f, 0.025f, 1} : p.Color, d.Roughness = p.Roughness, d.Metallic = p.Metallic, d.Emissive = p.Emissive;
                if (solid)
                    d.BaseColor = {0.55f, 0.55f, 0.56f, 1}, d.Roughness = 0.7f, d.Metallic = 0, d.Emissive = {};
                d.HasColors = p.Colors && !solid, d.HasVisible = !shadow && p.Visible;
                std::vector<std::pair<uint32_t, GpuBufferPtr>> buffers{{4, p.Vertices}, {5, p.Instances}, {6, p.Colors ? p.Colors : m_Empty}, {7, p.Visible ? p.Visible : m_Empty}};
                std::vector<std::pair<uint32_t, Image*>> images;
                if (!shadow)
                    images.push_back({41, m_Shadow.get()});
                const VkDescriptorSet set = m_Device.Bind(buffers, &d, sizeof(d), images);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Device.Layout(), 0, 1, &set, 0, nullptr);
                if (d.HasVisible)
                    vkCmdDrawIndirect(cb, static_cast<Buffer&>(*p.Arguments).Handle, 0, 1, 16);
                else
                    vkCmdDraw(cb, p.VertexCount, p.InstanceCount, 0, 0);
                ++Stats.Draws;
            }
        };
        const auto begin = [&](Image* color, Image* resolve, Image* depth, Image* depthResolve, uint32_t width, uint32_t height, bool clear, const Float4& background = {}) {
            VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, da{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            if (color)
            {
                m_Device.Transition(*color, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
                ca.imageView = color->View, ca.imageLayout = color->Layout, ca.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                ca.clearValue.color = {{background.x, background.y, background.z, 1}};
                if (resolve)
                    m_Device.Transition(*resolve, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL), ca.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT, ca.resolveImageView = resolve->View, ca.resolveImageLayout = resolve->Layout;
            }
            if (depth)
            {
                m_Device.Transition(*depth, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL);
                da.imageView = depth->View, da.imageLayout = depth->Layout, da.loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD, da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
                da.clearValue.depthStencil = {1, 0};
                if (depthResolve)
                    m_Device.Transition(*depthResolve, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL), da.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT, da.resolveImageView = depthResolve->View, da.resolveImageLayout = depthResolve->Layout;
            }
            VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
            ri.renderArea = {{0, 0}, {width, height}}, ri.layerCount = 1, ri.colorAttachmentCount = color != nullptr, ri.pColorAttachments = &ca, ri.pDepthAttachment = depth ? &da : nullptr;
            vkCmdBeginRendering(cb, &ri);
            const VkViewport viewport{0, float(height), float(width), -float(height), 0, 1}; // Vulkan の Y を D3D に合わせる
            const VkRect2D scissor{{0, 0}, {width, height}};
            vkCmdSetViewport(cb, 0, 1, &viewport), vkCmdSetScissor(cb, 0, 1, &scissor);
        };

        begin(nullptr, nullptr, m_Shadow.get(), nullptr, kShadowSize, kShadowSize, true);
        drawParts(true, 9, Pipeline("VS_Mesh", nullptr, VK_FORMAT_UNDEFINED, true, true, false, VK_SAMPLE_COUNT_1_BIT, false, false, true), false);
        vkCmdEndRendering(cb);
        m_Device.Transition(*m_Shadow, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

        begin(m_Color.get(), m_Resolved.get(), m_Depth.get(), m_DepthResolved.get(), w, h, true);
        const VkFormat format = m_Color->Format;
        const auto fullscreen = [&](VkPipeline pipeline, const SceneConstants& d, std::vector<std::pair<uint32_t, GpuBufferPtr>> buffers, std::vector<std::pair<uint32_t, Image*>> images) {
            const VkDescriptorSet set = m_Device.Bind(buffers, &d, sizeof(d), images);
            vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Device.Layout(), 0, 1, &set, 0, nullptr);
            vkCmdDraw(cb, 3, 1, 0, 0);
        };
        SceneConstants sky = c;
        sky.Mode = settings.Grid ? 5 : 0;
        fullscreen(Pipeline("VS_Screen", "PS_Sky", format, true, false, false, kSamples, false, false), sky, {}, {});
        const uint32_t mode = settings.Mode == ShadeMode::Normal ? 1 : (settings.Mode == ShadeMode::Attribute ? 4 : 0);
        if (settings.Mode != ShadeMode::Wire)
            drawParts(false, mode, Pipeline("VS_Mesh", "PS_Mesh", format, true, true, false, kSamples, false, false), settings.Mode == ShadeMode::Solid);
        if (settings.Wire || settings.Mode == ShadeMode::Wire)
            drawParts(false, 2, Pipeline("VS_Mesh", "PS_Mesh", format, true, false, false, kSamples, true, false), false);
        if (m_Sdf)
        {
            SceneConstants d = c;
            const BuiltinMaterial* material = FindBuiltinMaterial(m_Sdf->Material);
            if (!material)
                material = &BuiltinMaterials()[0];
            d.BaseColor = material->Color, d.Roughness = material->Roughness, d.Metallic = material->Metallic, d.Emissive = material->Emissive * material->EmissiveIntensity;
            d.BoxMin = m_Sdf->Box.Lo - Float3(radius * 1e-3f), d.BoxMax = m_Sdf->Box.Hi + Float3(radius * 1e-3f), d.StepScale = m_Sdf->Root->StepScale;
            d.Instructions = m_SdfProgram.Instructions, d.Output0 = m_SdfProgram.Outputs[0];
            fullscreen(Pipeline("VS_Screen", "PS_Sdf", format, true, true, false, kSamples, false, false), d, {{0, m_SdfProgram.Code}, {1, m_SdfProgram.Ramps}, {2, m_SdfProgram.Grids}, {3, m_Empty}}, {{41, m_Shadow.get()}});
        }
        vkCmdEndRendering(cb);
        if (m_Volume)
        {
            m_Device.Transition(*m_DepthResolved, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            begin(m_Resolved.get(), nullptr, nullptr, nullptr, w, h, false);
            SceneConstants d = c;
            const Bounds box = m_Volume->Box();
            const BuiltinMaterial* material = FindBuiltinMaterial(m_Volume->Material);
            d.BaseColor = material ? material->Color : Float4{0.95f, 0.95f, 0.97f, 1};
            if (material)
                d.Emissive = material->Emissive * material->EmissiveIntensity;
            d.BoxMin = box.Lo, d.BoxMax = box.Hi, d.VolumeOrigin = m_Volume->Origin, d.VolumeVoxel = m_Volume->VoxelSize;
            d.VolumeSize[0] = m_Volume->Nx, d.VolumeSize[1] = m_Volume->Ny, d.VolumeSize[2] = m_Volume->Nz;
            fullscreen(Pipeline("VS_Screen", "PS_Volume", format, false, false, true, VK_SAMPLE_COUNT_1_BIT, false, false), d, {{8, m_Density}}, {{42, m_DepthResolved.get()}});
            vkCmdEndRendering(cb);
        }
        m_Device.Transition(*m_Resolved, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        m_Device.Submit();
        for (const auto& p : m_Parts)
            Stats.VisibleInstances += p.Arguments ? static_cast<const uint32_t*>(static_cast<Buffer&>(*p.Arguments).Mapped)[1] : p.InstanceCount;
        return m_Resolved;
    }

    uint64_t PreviewRenderer::RegisterTexture(const ImagePtr& image)
    {
        for (const auto& [id, existing] : m_Textures)
            if (existing == image)
                return id;
        m_Textures[m_NextTexture] = image;
        return m_NextTexture++;
    }

#ifdef GEO_TOOL_IMGUI
    void PreviewRenderer::RenderUi(ImDrawData* data, Image& target, const Float4& clear)
    {
        if (data->Textures)
            for (ImTextureData* t : *data->Textures)
            {
                if (t->Status == ImTextureStatus_WantCreate || t->Status == ImTextureStatus_WantUpdates)
                {
                    // 差分転送はせず、作り直す（検証用なので単純さを優先）
                    m_Device.Submit();
                    if (t->TexID != ImTextureID_Invalid)
                        m_Textures.erase(t->TexID);
                    t->SetTexID(RegisterTexture(m_Device.CreateImage(uint32_t(t->Width), uint32_t(t->Height), VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, VK_SAMPLE_COUNT_1_BIT, t->GetPixels())));
                    t->SetStatus(ImTextureStatus_OK);
                }
                else if (t->Status == ImTextureStatus_WantDestroy)
                {
                    m_Device.Submit();
                    m_Textures.erase(t->TexID);
                    t->SetTexID(ImTextureID_Invalid), t->SetStatus(ImTextureStatus_Destroyed);
                }
            }
        const VkCommandBuffer cb = m_Device.Commands();
        m_Device.Transition(target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
        VkRenderingAttachmentInfo ca{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        ca.imageView = target.View, ca.imageLayout = target.Layout, ca.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE, ca.clearValue.color = {{clear.x, clear.y, clear.z, 1}};
        VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
        ri.renderArea = {{0, 0}, {target.Width, target.Height}}, ri.layerCount = 1, ri.colorAttachmentCount = 1, ri.pColorAttachments = &ca;
        vkCmdBeginRendering(cb, &ri);
        const VkViewport viewport{0, float(target.Height), float(target.Width), -float(target.Height), 0, 1};
        vkCmdSetViewport(cb, 0, 1, &viewport);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, Pipeline("VS_Ui", "PS_Ui", target.Format, false, false, true, VK_SAMPLE_COUNT_1_BIT, false, true));
        SceneConstants c{};
        c.UiScale = {2 / data->DisplaySize.x, 2 / data->DisplaySize.y};
        std::map<uint64_t, VkDescriptorSet> sets;
        const float scale = data->FramebufferScale.x;
        std::vector<GpuBufferPtr> alive;
        for (const ImDrawList* list : data->CmdLists)
        {
            if (list->IdxBuffer.empty())
                continue;
            const auto vertices = m_Device.CreateBuffer(size_t(list->VtxBuffer.Size) * sizeof(ImDrawVert), 4, list->VtxBuffer.Data), indices = m_Device.CreateBuffer(size_t(list->IdxBuffer.Size) * sizeof(ImDrawIdx), 4, list->IdxBuffer.Data);
            alive.push_back(vertices), alive.push_back(indices);
            const VkDeviceSize zero = 0;
            vkCmdBindVertexBuffers(cb, 0, 1, &static_cast<Buffer&>(*vertices).Handle, &zero);
            vkCmdBindIndexBuffer(cb, static_cast<Buffer&>(*indices).Handle, 0, sizeof(ImDrawIdx) == 2 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
            for (const ImDrawCmd& cmd : list->CmdBuffer)
            {
                if (cmd.UserCallback)
                    continue;
                const float x0 = (std::max)(cmd.ClipRect.x * scale, 0.0f), y0 = (std::max)(cmd.ClipRect.y * scale, 0.0f), x1 = (std::min)(cmd.ClipRect.z * scale, float(target.Width)), y1 = (std::min)(cmd.ClipRect.w * scale, float(target.Height));
                if (x1 <= x0 || y1 <= y0)
                    continue;
                const VkRect2D scissor{{int32_t(x0), int32_t(y0)}, {uint32_t(x1 - x0), uint32_t(y1 - y0)}};
                vkCmdSetScissor(cb, 0, 1, &scissor);
                const uint64_t id = cmd.GetTexID();
                VkDescriptorSet& set = sets[id];
                if (!set)
                    set = m_Device.Bind({}, &c, sizeof(c), {{40, m_Textures.at(id).get()}}, true);
                vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, m_Device.Layout(), 0, 1, &set, 0, nullptr);
                vkCmdDrawIndexed(cb, cmd.ElemCount, 1, cmd.IdxOffset, int32_t(cmd.VtxOffset), 0);
            }
        }
        vkCmdEndRendering(cb);
        m_Device.Submit();
    }
#endif
}
