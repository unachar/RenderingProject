#include "pch.h"
#include "dxccompiler.h"
#include "rendering/scenedepth.h"
#include "materialpreview.h"
#include "neuralbrdf.h"
#include "persistentpsocache.h"
#include "animationpreviewcontext.h"
#include "animationmodel.h"
#include "thumbnailpreviewcontext.h"
#include "assets/thumbnailgeometry.h"
#include "materialmanager.h"
#include "editor/materialgraphtextures.h"
#include "materialbindings.h"
#include "livetoonstyle.h"
#include "frameconstants.h"
#include "graphicsdevice.h"
#include "shaderpipelines.h"
#include "shaderdescription.h"
#include "scenepasses.h"
#include "texturemanager.h"
#include "staticmodel.h"
#include "imguimanager.h"
#include "materialvalidation.h"
#include "rendererstate.h"
#include "graphicslog.h"
#include <cmath>
#include <mutex>

namespace
{
    constexpr UINT previewSize = 512;
    constexpr UINT constantBytes = 32768; // 本番のライトバッファの予約サイズに合わせる。
    std::mutex thumbnailPipelineMutex;
    std::array<ComPtr<ID3D12PipelineState>, 12> thumbnailPipelines;
    DXGI_FORMAT thumbnailPipelineFormat = DXGI_FORMAT_UNKNOWN;

    struct PreviewState : RendererState
    {
        static constexpr UINT NeuralUavIndex = g_kMATERIAL_PREVIEW_SRV_INDEX + 1;
        static_assert(NeuralUavIndex < g_kTRANSMITTANCE_SHADOW_SRV_START);

        struct DisplacedFrame
        {
            AssetHandle Texture = 0;
            uint64_t Generation = 0;
            float Scale = 0;
            std::array<float, 2> Offset{};
        };

        UINT Size = previewSize;
        UINT SrvIndex = g_kMATERIAL_PREVIEW_SRV_INDEX;
        UINT TextureBase = g_kTHUMBNAIL_DESCRIPTOR_START;
        ComPtr<ID3D12Resource> PreviewConstants;
        uint8_t* MappedPreviewConstants = nullptr; // アップロードバッファは常時マップしておく（描画ごとに Map / Unmap しない）
        XMFLOAT3 Center{};
        XMFLOAT3 ModelOrigin{};
        float Near = 0.05f;
        float Far = 100.0f;
        bool Visible = false;
        bool NeuralTargetSupported = false;
        bool NeuralPreview = false;
        AssetHandle Material = 0;
        int Shape = 0;
        float Yaw = 0.45f;
        float Pitch = 0.2f;
        float Distance = 4.5f;
        float LightIntensity = 2.0f;
        string Error;
        ComPtr<ID3D12Resource> Target;
        ComPtr<ID3D12Resource> Depth;
        ComPtr<ID3D12DescriptorHeap> RTVHeap;
        ComPtr<ID3D12DescriptorHeap> DSVHeap;
        ComPtr<ID3D12Resource> Lights;
        ComPtr<ID3D12Resource> OpticsGlobals;
        uint8_t* MappedOpticsGlobals = nullptr;
        uint8_t* MappedLights = nullptr;
        array<ComPtr<ID3D12Resource>, 3> Vertices;
        array<D3D12_VERTEX_BUFFER_VIEW, 3> Views{};
        array<vector<StaticModelVertex>, 3> BaseGeometry;
        array<ComPtr<ID3D12Resource>, 3> DisplacedVertices;
        array<uint8_t*, 3> MappedVertices{};
        array<array<DisplacedFrame, g_kFRAME_COUNT>, 3> DisplacedFrames{};
        array<ComPtr<ID3D12PipelineState>, 24> Pipelines;
        array<ComPtr<ID3D12PipelineState>, 2> DebugPipelines;
        ID3D12PipelineState* DebugPipeline(bool wireframe);

        // マテリアルエディターのスタジオ（スカイボックス + 床）。サムネイル / アニメーションでは使わない。
        int EnvironmentTexture = -1;
        ComPtr<ID3D12Resource> FloorVertices;
        D3D12_VERTEX_BUFFER_VIEW FloorView{};
        ComPtr<ID3D12Resource> FloorConstants;
        uint8_t* MappedFloorConstants = nullptr;
        ComPtr<ID3D12PipelineState> SkyPipelineState;
        bool IsStudio() const { return SrvIndex == g_kMATERIAL_PREVIEW_SRV_INDEX; }
        bool InitializeStudio();
        ID3D12PipelineState* SkyPipeline();

        D3D12_CPU_DESCRIPTOR_HANDLE CpuSrv() const
        {
            return CD3DX12_CPU_DESCRIPTOR_HANDLE(FrameConstants::GetCbvHeap()->GetCPUDescriptorHandleForHeapStart(),
                                                 SrvIndex, FrameConstants::GetCbvIncrementSize());
        }

        D3D12_GPU_DESCRIPTOR_HANDLE GpuSrv() const
        {
            return CD3DX12_GPU_DESCRIPTOR_HANDLE(FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart(),
                                                 SrvIndex, FrameConstants::GetCbvIncrementSize());
        }

        bool Initialize();
        D3D12_VERTEX_BUFFER_VIEW DisplacementView(const MaterialAssetData& material);
        ID3D12PipelineState* Pipeline(const MaterialComponent& material);
    };

    PreviewState preview;

    StaticModelVertex Vertex(float x, float y, float z, float nx, float ny, float nz, float u, float v)
    {
        return {{x, y, z}, {nx, ny, nz}, {u, v}, {1, 1, 1, 11}};
    }

    void Triangle(vector<StaticModelVertex>& vertices, StaticModelVertex first, StaticModelVertex second,
                  StaticModelVertex third)
    {
        const auto edge1 = XMVectorSubtract(XMLoadFloat3(&second.Position), XMLoadFloat3(&first.Position));
        const auto edge2 = XMVectorSubtract(XMLoadFloat3(&third.Position), XMLoadFloat3(&first.Position));
        if (XMVectorGetX(XMVector3Dot(XMVector3Cross(edge1, edge2), XMLoadFloat3(&first.Normal))) < 0)
        {
            swap(second, third);
        }
        vertices.push_back(first);
        vertices.push_back(second);
        vertices.push_back(third);
    }

    vector<StaticModelVertex> MakeGeometry(int shape, bool dense = false)
    {
        vector<StaticModelVertex> vertices;
        if (shape == 0)
        {
            const int latitudes = dense ? 32 : 16;
            const int longitudes = latitudes * 2;
            const auto sphereVertex = [latitudes, longitudes](int latitude, int longitude) {
                const float u = static_cast<float>(longitude) / longitudes;
                const float v = static_cast<float>(latitude) / latitudes;
                const float angle = u * XM_2PI;
                const float polar = v * XM_PI;
                const float x = sinf(polar) * cosf(angle);
                const float y = cosf(polar);
                const float z = sinf(polar) * sinf(angle);
                return Vertex(x, y, z, x, y, z, u, v);
            };
            for (int latitude = 0; latitude < latitudes; ++latitude)
            {
                for (int longitude = 0; longitude < longitudes; ++longitude)
                {
                    const auto first = sphereVertex(latitude, longitude);
                    const auto second = sphereVertex(latitude + 1, longitude);
                    const auto third = sphereVertex(latitude + 1, longitude + 1);
                    const auto fourth = sphereVertex(latitude, longitude + 1);
                    Triangle(vertices, first, second, third);
                    Triangle(vertices, first, third, fourth);
                }
            }
        }
        else
        {
            const int subdivisions = dense ? 24 : 1;
            const int faces = 6;
            for (int face = 0; face < faces; ++face)
            {
                if (shape == 2 && face != 4)
                {
                    continue;
                }
                const int axis = face / 2;
                float direction = -1.0f;
                if ((face & 1) != 0)
                {
                    direction = 1.0f;
                }
                array<StaticModelVertex, 4> corners;
                for (int corner = 0; corner < 4; ++corner)
                {
                    float position[3]{};
                    float normal[3]{};
                    position[axis] = direction;
                    normal[axis] = direction;
                    position[(axis + 1) % 3] = ((corner & 1) != 0) ? 1.0f : -1.0f;
                    position[(axis + 2) % 3] = ((corner & 2) != 0) ? 1.0f : -1.0f;
                    if (shape == 2)
                    {
                        position[axis] = 0;
                    }
                    // Image UVs start at the top left when looking at the outside of a face.
                    // Derive them from a face-local right/up frame, not the corner bit order.
                    float horizontal;
                    float vertical;
                    if (axis == 1)
                    {
                        horizontal = position[0];
                        vertical = direction * position[2];
                    }
                    else
                    {
                        horizontal = -normal[2] * position[0] + normal[0] * position[2];
                        vertical = position[1];
                    }
                    const float u = (horizontal + 1.0f) * 0.5f;
                    const float v = (1.0f - vertical) * 0.5f;
                    corners[corner] =
                        Vertex(position[0], position[1], position[2], normal[0], normal[1], normal[2], u, v);
                }
                const auto point = [&](int x, int y) {
                    const float u = static_cast<float>(x) / subdivisions;
                    const float v = static_cast<float>(y) / subdivisions;
                    const auto interpolate = [u, v](float first, float second, float third) {
                        return first + (second - first) * u + (third - first) * v;
                    };
                    const auto& a = corners[0];
                    const auto& b = corners[1];
                    const auto& c = corners[2];
                    return Vertex(interpolate(a.Position.x, b.Position.x, c.Position.x),
                                  interpolate(a.Position.y, b.Position.y, c.Position.y),
                                  interpolate(a.Position.z, b.Position.z, c.Position.z),
                                  a.Normal.x, a.Normal.y, a.Normal.z,
                                  interpolate(a.TexCoord.x, b.TexCoord.x, c.TexCoord.x),
                                  interpolate(a.TexCoord.y, b.TexCoord.y, c.TexCoord.y));
                };
                for (int y = 0; y < subdivisions; ++y)
                {
                    for (int x = 0; x < subdivisions; ++x)
                    {
                        const auto a = point(x, y);
                        const auto b = point(x + 1, y);
                        const auto c = point(x, y + 1);
                        const auto d = point(x + 1, y + 1);
                        Triangle(vertices, a, b, c);
                        Triangle(vertices, b, d, c);
                    }
                }
            }
        }
        return vertices;
    }

    // プレビュー形状（-1〜1 の範囲）の真下に置く床。物体の底面と Z ファイティングしないよう少し下げる。
    constexpr float floorHeight = -1.002f;
    constexpr float floorHalfExtent = 4.0f;
    constexpr float floorTextureRepeat = 4.0f;

    vector<StaticModelVertex> MakeFloorGeometry()
    {
        const auto corner = [](float x, float z) {
            return Vertex(x * floorHalfExtent, floorHeight, z * floorHalfExtent, 0, 1, 0,
                          (x + 1.0f) * 0.5f * floorTextureRepeat, (1.0f - z) * 0.5f * floorTextureRepeat);
        };
        vector<StaticModelVertex> vertices;
        Triangle(vertices, corner(-1, -1), corner(1, -1), corner(1, 1));
        Triangle(vertices, corner(-1, -1), corner(1, 1), corner(-1, 1));
        return vertices;
    }

    MaterialComponent MakeFloorMaterial()
    {
        MaterialComponent floor;
        floor.BaseColor = {0.45f, 0.45f, 0.45f, 1.0f};
        floor.Metallic = 0.0f;
        floor.Roughness = 0.8f;
        floor.AssetCull = MaterialCull::Back; // 床の下からはスカイが見えるようにする。
        return floor;
    }

    bool PreviewState::Initialize()
    {
        if (Target)
        {
            return true;
        }
        auto* device = GraphicsDevice::GetDevice();
        if (!device)
        {
            return false;
        }
        const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        auto target = CD3DX12_RESOURCE_DESC::Tex2D(GetSceneColorFormat(), Size, Size, 1, 1, 1, 0,
                                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_FEATURE_DATA_FORMAT_SUPPORT formatSupport{target.Format};
        NeuralTargetSupported = IsStudio() &&
            SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &formatSupport, sizeof(formatSupport))) &&
            (formatSupport.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE) != 0;
        if (NeuralTargetSupported)
        {
            target.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        }
        D3D12_CLEAR_VALUE clear{};
        clear.Format = target.Format;
        clear.Color[0] = 0.12f;
        clear.Color[1] = 0.13f;
        clear.Color[2] = 0.16f;
        clear.Color[3] = 1;
        if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &target,
                                                   D3D12FixBufferState(&defaultHeap, &target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clear,
                                                   IID_PPV_ARGS(&Target))))
        {
            Error = "Failed to create material preview target";
            return false;
        }
        target.Format = DXGI_FORMAT_D32_FLOAT;
        target.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;
        clear.Format = target.Format;
        clear.DepthStencil.Depth = 0.0f;
        if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &target,
                                                   D3D12FixBufferState(&defaultHeap, &target, D3D12_RESOURCE_STATE_DEPTH_WRITE), &clear, IID_PPV_ARGS(&Depth))))
        {
            Error = "Failed to create preview depth";
            Target.Reset();
            return false;
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.NumDescriptors = 1;
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&RTVHeap))))
        {
            Target.Reset();
            return false;
        }
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&DSVHeap))))
        {
            Target.Reset();
            return false;
        }
        device->CreateRenderTargetView(Target.Get(), nullptr, RTVHeap->GetCPUDescriptorHandleForHeapStart());
        device->CreateDepthStencilView(Depth.Get(), nullptr, DSVHeap->GetCPUDescriptorHandleForHeapStart());
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = Target->GetDesc().Format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(Target.Get(), &srv, CpuSrv());
        if (NeuralTargetSupported)
        {
            const CD3DX12_CPU_DESCRIPTOR_HANDLE uav(
                FrameConstants::GetCbvHeap()->GetCPUDescriptorHandleForHeapStart(), NeuralUavIndex,
                FrameConstants::GetCbvIncrementSize());
            D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
            view.Format = srv.Format;
            view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(Target.Get(), nullptr, &view, uav);
        }
        const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto lightDescription = CD3DX12_RESOURCE_DESC::Buffer(constantBytes * g_kFRAME_COUNT);
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &lightDescription,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&Lights))) ||
            FAILED(Lights->Map(0, nullptr, reinterpret_cast<void**>(&MappedLights))))
        {
            Error = "Failed to create preview lighting constants";
            Target.Reset();
            return false;
        }
        memset(MappedLights, 0, constantBytes * g_kFRAME_COUNT);
        // b5 はフラグ、パラメーター、160個のライトフラグを含む。2592バイトを2816バイトに整列する。
        const auto opticsDescription = CD3DX12_RESOURCE_DESC::Buffer(2816 * g_kFRAME_COUNT);
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &opticsDescription,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&OpticsGlobals))) ||
            FAILED(OpticsGlobals->Map(0, nullptr, reinterpret_cast<void**>(&MappedOpticsGlobals))))
        {
            Error = "Failed to create material optics preview constants";
            Target.Reset();
            return false;
        }
        memset(MappedOpticsGlobals, 0, 2816 * g_kFRAME_COUNT);
        const int shapeCount = SrvIndex == g_kMATERIAL_PREVIEW_SRV_INDEX ? 3 : 1;
        for (int shape = 0; shape < shapeCount; ++shape)
        {
            const auto vertices = MakeGeometry(shape);
            const UINT bytes = static_cast<UINT>(vertices.size() * sizeof(StaticModelVertex));
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes);
            if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &description,
                                                       D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                       IID_PPV_ARGS(&Vertices[shape]))))
            {
                Error = "Failed to create preview mesh";
                Target.Reset();
                return false;
            }
            void* mapped = nullptr;
            if (FAILED(Vertices[shape]->Map(0, nullptr, &mapped)))
            {
                Target.Reset();
                return false;
            }
            memcpy(mapped, vertices.data(), bytes);
            Vertices[shape]->Unmap(0, nullptr);
            Views[shape] = {Vertices[shape]->GetGPUVirtualAddress(), bytes, sizeof(StaticModelVertex)};
        }
        if (IsStudio() && !InitializeStudio())
        {
            Target.Reset();
            return false;
        }
        return true;
    }

    bool PreviewState::InitializeStudio()
    {
        auto* device = GraphicsDevice::GetDevice();
        const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto floor = MakeFloorGeometry();
        const UINT floorBytes = static_cast<UINT>(floor.size() * sizeof(StaticModelVertex));
        const auto floorDescription = CD3DX12_RESOURCE_DESC::Buffer(floorBytes);
        void* mappedFloor = nullptr;
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &floorDescription,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&FloorVertices))) ||
            FAILED(FloorVertices->Map(0, nullptr, &mappedFloor)))
        {
            Error = "Failed to create preview floor mesh";
            return false;
        }
        memcpy(mappedFloor, floor.data(), floorBytes);
        FloorVertices->Unmap(0, nullptr);
        FloorView = {FloorVertices->GetGPUVirtualAddress(), floorBytes, sizeof(StaticModelVertex)};

        // 床のマテリアル定数は物体と別のバッファに置く（同じフレームで両方を描くため）。
        const auto constantsDescription =
            CD3DX12_RESOURCE_DESC::Buffer(RendererState::g_kPBR_CB_ALIGNED_SIZE * RendererState::g_kFRAME_COUNT);
        if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &constantsDescription,
                                                   D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                   IID_PPV_ARGS(&FloorConstants))) ||
            FAILED(FloorConstants->Map(0, nullptr, reinterpret_cast<void**>(&MappedFloorConstants))))
        {
            Error = "Failed to create preview floor constants";
            return false;
        }

        // スカイボックス兼 IBL の環境マップ（緯度経度の HDR）。
        EnvironmentTexture = TextureManager::LoadTexture("asset\\model\\sky\\debris_basement_corridor_1k.hdr");
        return true;
    }

    D3D12_VERTEX_BUFFER_VIEW PreviewState::DisplacementView(const MaterialAssetData& material)
    {
        const auto texture = material.DisplacementMap;
        if (!texture || material.DisplacementScale == 0 || !MaterialGraphTextures::IsReady(texture))
        {
            return Views[Shape];
        }
        auto& base = BaseGeometry[Shape];
        if (base.empty())
        {
            base = MakeGeometry(Shape, true);
        }
        const UINT bytes = static_cast<UINT>(base.size() * sizeof(StaticModelVertex));
        auto& buffer = DisplacedVertices[Shape];
        auto& mapped = MappedVertices[Shape];
        if (!buffer)
        {
            const CD3DX12_HEAP_PROPERTIES heap(D3D12_HEAP_TYPE_UPLOAD);
            const auto description = CD3DX12_RESOURCE_DESC::Buffer(static_cast<UINT64>(bytes) * g_kFRAME_COUNT);
            if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &description, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                    IID_PPV_ARGS(&buffer))) ||
                FAILED(buffer->Map(0, nullptr, reinterpret_cast<void**>(&mapped))))
            {
                buffer.Reset();
                return Views[Shape];
            }
        }

        const UINT frame = GraphicsDevice::GetFrameIndex();
        const UINT64 byteOffset = static_cast<UINT64>(frame) * bytes;
        auto& cached = DisplacedFrames[Shape][frame];
        const auto generation = MaterialGraphTextures::Generation();
        const float time = MaterialManager::GraphTime();
        const std::array<float, 2> offset = {
            std::remainder(time * material.DisplacementScroll[0], 1.0f),
            std::remainder(time * material.DisplacementScroll[1], 1.0f)};
        if (cached.Texture != texture || cached.Generation != generation ||
            cached.Scale != material.DisplacementScale || cached.Offset != offset)
        {
            auto displaced = base;
            for (auto& vertex : displaced)
            {
                float height[4]{};
                MaterialGraphTextures::Sample(texture, vertex.TexCoord.x + offset[0],
                                              vertex.TexCoord.y + offset[1], true, height);
                const auto position = XMVectorMultiplyAdd(
                    XMLoadFloat3(&vertex.Normal), XMVectorReplicate(height[0] * material.DisplacementScale),
                    XMLoadFloat3(&vertex.Position));
                XMStoreFloat3(&vertex.Position, position);
            }
            // Keep the sphere's smooth normals and add the change in each triangle's slope.
            const auto faceNormal = [](const StaticModelVertex* triangle) {
                const auto origin = XMLoadFloat3(&triangle[0].Position);
                return XMVector3Normalize(XMVector3Cross(
                    XMLoadFloat3(&triangle[1].Position) - origin, XMLoadFloat3(&triangle[2].Position) - origin));
            };
            for (size_t i = 0; i < displaced.size(); i += 3)
            {
                const auto normalDelta = faceNormal(displaced.data() + i) - faceNormal(base.data() + i);
                for (size_t j = i; j < i + 3; ++j)
                {
                    auto& normal = displaced[j].Normal;
                    XMStoreFloat3(&normal, XMVector3Normalize(XMLoadFloat3(&normal) + normalDelta));
                }
            }
            memcpy(mapped + byteOffset, displaced.data(), bytes);
            cached = {texture, generation, material.DisplacementScale, offset};
        }
        return {buffer->GetGPUVirtualAddress() + byteOffset, bytes, sizeof(StaticModelVertex)};
    }

    ID3D12PipelineState* PreviewState::Pipeline(const MaterialComponent& material)
    {
        size_t index = static_cast<size_t>(material.AssetCull);
        if (!material.AssetDepthWrite || material.IsTransparent)
        {
            index += 3;
        }
        if (material.IsTransparent)
        {
            index += 6;
        }
        if (SrvIndex == g_kMATERIAL_PREVIEW_SRV_INDEX && material.Transmission > 0.0f)
        {
            index += 12;
        }
        if (Pipelines[index])
        {
            return Pipelines[index].Get();
        }
        // Thumbnail targets have independent constants, but share identical pipeline states.
        const bool thumbnail = SrvIndex != g_kMATERIAL_PREVIEW_SRV_INDEX;
        std::unique_lock cacheLock(thumbnailPipelineMutex, std::defer_lock);
        if (thumbnail)
        {
            cacheLock.lock();
            const auto format = Target->GetDesc().Format;
            if (thumbnailPipelineFormat != format)
            {
                thumbnailPipelines = {};
                thumbnailPipelineFormat = format;
            }
            if (thumbnailPipelines[index])
            {
                Pipelines[index] = thumbnailPipelines[index];
                return Pipelines[index].Get();
            }
        }
        ComPtr<ID3DBlob> vertex;
        ComPtr<ID3DBlob> pixel;
        ShaderDescription shader;
        shader.csoPath = "shader/hlsl/build/modelshaderVS.cso";
        shader.ppBlob = vertex.GetAddressOf();
        if (!ShaderPipelines::LoadShaderBlob(shader))
        {
            Error = "Preview failed to load production vertex shader";
            return nullptr;
        }
        shader.csoPath = "shader/hlsl/build/modelshaderPS.cso";
        shader.ppBlob = pixel.GetAddressOf();
        if (!ShaderPipelines::LoadShaderBlob(shader))
        {
            Error = "Preview failed to load production PBR shader";
            return nullptr;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC description{};
        description.pRootSignature = ShaderPipelines::GetModelRootSignature();
        description.VS = CD3DX12_SHADER_BYTECODE(vertex.Get());
        description.PS = CD3DX12_SHADER_BYTECODE(pixel.Get());
        description.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        if (material.AssetCull == MaterialCull::None)
        {
            description.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        }
        else if (material.AssetCull == MaterialCull::Front)
        {
            description.RasterizerState.CullMode = D3D12_CULL_MODE_FRONT;
        }
        description.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        description.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        if (!material.AssetDepthWrite || material.IsTransparent)
        {
            description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        }
        if (SrvIndex == g_kMATERIAL_PREVIEW_SRV_INDEX && material.Transmission > 0.0f)
        {
            description.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
            description.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ALL;
        }
        description.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        if (material.IsTransparent)
        {
            auto& blend = description.BlendState.RenderTarget[0];
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_ONE;
            blend.DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
            blend.SrcBlendAlpha = D3D12_BLEND_ONE;
            blend.DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
        }
        description.SampleMask = UINT_MAX;
        description.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        description.NumRenderTargets = 1;
        description.RTVFormats[0] = Target->GetDesc().Format;
        description.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        description.SampleDesc.Count = 1;
        const D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        description.InputLayout = {layout, 4};
        const HRESULT pipelineResult =
            PersistentPsoCache::Graphics(GraphicsDevice::GetDevice(), description, Pipelines[index]);
        if (FAILED(pipelineResult))
        {
            Error = "Failed to create production preview PSO";
            WriteGraphicsLog("Material preview: PSO creation failed, HRESULT=0x%08X, variant=%zu\n",
                             static_cast<unsigned int>(pipelineResult), index);
            return nullptr;
        }
        if (thumbnail)
        {
            thumbnailPipelines[index] = Pipelines[index];
        }
        return Pipelines[index].Get();
    }
    ID3D12PipelineState* PreviewState::DebugPipeline(bool wireframe)
    {
        auto& pipeline = DebugPipelines[wireframe ? 1 : 0];
        if (pipeline)
        {
            return pipeline.Get();
        }
        ComPtr<ID3DBlob> vertex;
        ComPtr<ID3DBlob> pixel;
        constexpr auto path = L"shader/hlsl/AnimationPreviewDebug.hlsl";
        if (FAILED(D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "VSMain", "vs_5_1",
                                      0, 0, vertex.GetAddressOf(), nullptr)) ||
            FAILED(D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "PSMain", "ps_5_1",
                                      0, 0, pixel.GetAddressOf(), nullptr)))
        {
            Error = "デバッグ描画シェーダーをコンパイルできません";
            return nullptr;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = ShaderPipelines::GetModelRootSignature();
        desc.VS = CD3DX12_SHADER_BYTECODE(vertex.Get());
        desc.PS = CD3DX12_SHADER_BYTECODE(pixel.Get());
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.FillMode = wireframe ? D3D12_FILL_MODE_WIREFRAME : D3D12_FILL_MODE_SOLID;
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = Target->GetDesc().Format;
        desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        desc.SampleDesc.Count = 1;
        const D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"BLENDWEIGHT", 0, DXGI_FORMAT_R32_FLOAT, 1, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        desc.InputLayout = {layout, 2};
        if (FAILED(PersistentPsoCache::Graphics(GraphicsDevice::GetDevice(), desc, pipeline)))
        {
            Error = "デバッグ描画パイプラインを作成できません";
            return nullptr;
        }
        return pipeline.Get();
    }

    ID3D12PipelineState* PreviewState::SkyPipeline()
    {
        if (SkyPipelineState)
        {
            return SkyPipelineState.Get();
        }
        ComPtr<ID3DBlob> vertex;
        ComPtr<ID3DBlob> pixel;
        constexpr auto path = L"shader/hlsl/MaterialPreviewSky.hlsl";
        if (FAILED(D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "VSMain", "vs_5_1",
                                      0, 0, vertex.GetAddressOf(), nullptr)) ||
            FAILED(D3DCompileFromFile(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "PSMain", "ps_5_1",
                                      0, 0, pixel.GetAddressOf(), nullptr)))
        {
            Error = "スカイボックスのシェーダーをコンパイルできません";
            return nullptr;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = ShaderPipelines::GetModelRootSignature();
        desc.VS = CD3DX12_SHADER_BYTECODE(vertex.Get());
        desc.PS = CD3DX12_SHADER_BYTECODE(pixel.Get());
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE; // カメラは立方体の内側にある。
        // 背景として最初に描くので、深度は読み書きしない。
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthEnable = FALSE;
        desc.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        desc.NumRenderTargets = 1;
        desc.RTVFormats[0] = Target->GetDesc().Format;
        desc.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        desc.SampleDesc.Count = 1;
        const D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        desc.InputLayout = {layout, 1};
        if (FAILED(PersistentPsoCache::Graphics(GraphicsDevice::GetDevice(), desc, SkyPipelineState)))
        {
            Error = "スカイボックスのパイプラインを作成できません";
            return nullptr;
        }
        return SkyPipelineState.Get();
    }
} // 名前空間

void MaterialPreview::SetVisible(bool visible)
{
    preview.Visible = visible;
    if (!visible)
    {
        preview.NeuralPreview = false;
    }
}

void MaterialPreview::DrawControls()
{
    // 形状：球 / キューブ / 平面 のセグメントボタン（UE のプレビューツールバーと同じ並び）
    static const char* kShapes[] = {"球", "キューブ", "平面"};
    const float available = ImGui::GetContentRegionAvail().x;
    const float spacing = 1.0f;
    const float buttonWidth = (std::max)(40.0f, (std::min)(80.0f, (available - spacing * 2.0f) / 3.0f));
    for (int i = 0; i < 3; ++i)
    {
        if (i > 0)
        {
            ImGui::SameLine(0.0f, spacing);
        }
        const bool active = preview.Shape == i;
        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImGui::GetStyleColorVec4(ImGuiCol_HeaderActive));
        }
        ImGui::PushID(i);
        if (ImGui::Button(kShapes[i], ImVec2(buttonWidth, 0.0f)))
        {
            preview.Shape = i;
        }
        ImGui::PopID();
        if (active)
        {
            ImGui::PopStyleColor(2);
        }
    }

    ImGui::SetNextItemWidth((std::max)(80.0f, ImGui::GetContentRegionAvail().x * 0.6f));
    ImGui::SliderFloat("ライト", &preview.LightIntensity, 0, 5);
    if (ImGui::Button("カメラをリセット"))
    {
        preview.Yaw = 0.45f;
        preview.Pitch = 0.2f;
        preview.Distance = 4.5f;
    }
    ImGui::SameLine();
    ImGui::TextDisabled("ドラッグ: 回転 / ホイール: ズーム");
    if (preview.NeuralTargetSupported)
    {
        preview.NeuralPreview = NeuralBrdf::DrawControls();
    }
}

void MaterialPreview::DrawImage(AssetHandle material)
{
    preview.Material = material;
    preview.Visible = true;
    if (!preview.Initialize())
    {
        ImGui::TextWrapped("%s", preview.Error.c_str());
        return;
    }
    const auto available = ImGui::GetContentRegionAvail();
    const float side = min(available.x, available.y);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0, 0));
    ImGui::ImageButton("##PreviewOrbit", static_cast<ImTextureID>(preview.GpuSrv().ptr), ImVec2(side, side),
                       ImVec2(0, 0), ImVec2(1, 1), ImVec4(0, 0, 0, 0));
    // プレビューがホイールを受け取り、親の設定パネルへスクロールを渡さない。
    ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
    ImGui::PopStyleVar();
    const auto imageMinimum = ImGui::GetItemRectMin();
    const auto imageMaximum = ImGui::GetItemRectMax();
    MaterialValidation::CaptureDropTarget("Preview", imageMinimum.x, imageMinimum.y, imageMaximum.x, imageMaximum.y);
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
    {
        const auto& input = ImGui::GetIO();
        preview.Yaw += input.MouseDelta.x * 0.01f;
        preview.Pitch = clamp(preview.Pitch + input.MouseDelta.y * 0.01f, -1.4f, 1.4f);
    }
    if (ImGui::IsItemHovered())
    {
        auto& input = ImGui::GetIO();
        preview.Distance = clamp(preview.Distance - input.MouseWheel * 0.25f, 1.5f, 12.0f);
    }
    if (!preview.Error.empty())
    {
        ImGui::TextWrapped("%s", preview.Error.c_str());
    }
}

bool MaterialPreview::PrepareStartupAssets()
{
    if (!preview.Initialize())
    {
        WriteGraphicsLog("Startup material preview: initialization failed: %s\n", preview.Error.c_str());
        return false;
    }
    MaterialComponent defaultMaterial;
    if (!preview.Pipeline(defaultMaterial))
    {
        WriteGraphicsLog("Startup material preview: default material failed: %s\n", preview.Error.c_str());
        return false;
    }
    for (const auto handle : MaterialManager::Registry().HandlesOfType(AssetType::Material))
    {
        if (!preview.Pipeline(MaterialManager::GetRuntime(handle).Binding))
        {
            WriteGraphicsLog("Startup material preview: material %s failed: %s\n",
                             FormatAssetHandle(handle).c_str(), preview.Error.c_str());
            return false;
        }
    }
    return true;
}

namespace
{
    ConstantBuffer3D PreviewCameraConstants(const PreviewState& preview)
    {
        const XMFLOAT3 eye = {sinf(preview.Yaw) * cosf(preview.Pitch) * preview.Distance + preview.Center.x,
                              sinf(preview.Pitch) * preview.Distance + preview.Center.y,
                              -cosf(preview.Yaw) * cosf(preview.Pitch) * preview.Distance + preview.Center.z};
        ConstantBuffer3D constants;
        constants.World = XMMatrixTranspose(XMMatrixTranslation(
            -preview.ModelOrigin.x, -preview.ModelOrigin.y, -preview.ModelOrigin.z));
        constants.View = XMMatrixTranspose(
            XMMatrixLookAtLH(XMLoadFloat3(&eye), XMLoadFloat3(&preview.Center), XMVectorSet(0, 1, 0, 0)));
        constants.Projection = XMMatrixTranspose(SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, 1, preview.Near));
        constants.CameraPos = eye;
        return constants;
    }

    void WriteMaterialDrawConstants(const PreviewState& preview, const MaterialComponent& material,
                                    ConstantBuffer3D& constants)
    {
        constants.UseTexture = material.UseTexture;
        constants.UseNormalMap = material.NormalMapID >= 0;
        constants.MaterialMode = 1;
        constants.ShaderClass = static_cast<int>(material.ShaderClass);
        constants.MaterialMetallic = material.Metallic;
        constants.MaterialRoughness = material.Roughness;
        constants.MaterialFresnel = material.Fresnel;
        constants.MaterialAlpha = material.Alpha;
        constants.ViewportSize = {static_cast<float>(preview.Size), static_cast<float>(preview.Size)};
        constants.MaterialIsTransparent = material.IsTransparent;
    }

    // スタジオの背景（スカイボックス）と床を、物体より先に描く。
    // ライト・光学定数・t6（環境マップ）は呼び出し側で設定済みであること。
    bool DrawStudioBackground(PreviewState& preview)
    {
        static const MaterialComponent floorMaterial = MakeFloorMaterial();
        auto* skyPipeline = preview.SkyPipeline();
        auto* floorPipeline = preview.Pipeline(floorMaterial);
        if (!skyPipeline || !floorPipeline)
        {
            return false;
        }
        const auto skyConstants = FrameConstants::AllocateTransientConstantBuffer(PreviewCameraConstants(preview));
        auto floorCamera = PreviewCameraConstants(preview);
        WriteMaterialDrawConstants(preview, floorMaterial, floorCamera);
        const auto floorConstants = FrameConstants::AllocateTransientConstantBuffer(floorCamera);
        if (!skyConstants.ptr || !floorConstants.ptr)
        {
            preview.Error = "Preview frame constant budget exhausted";
            return false;
        }
        auto* commands = GraphicsDevice::GetCommandList();

        // スカイボックス：キューブ形状の頂点をカメラ中心の向きとして使う。
        commands->SetPipelineState(skyPipeline);
        commands->SetGraphicsRootDescriptorTable(0, skyConstants);
        const auto& skyView = preview.Views[1];
        commands->IASetVertexBuffers(0, 1, &skyView);
        commands->IASetIndexBuffer(nullptr);
        commands->DrawInstanced(skyView.SizeInBytes / skyView.StrideInBytes, 1, 0, 0);

        // 床：物体と同じ本番 PBR シェーダー・同じライト / IBL で描く（影はシェーダーで形状から求める）。
        commands->SetPipelineState(floorPipeline);
        commands->SetGraphicsRootDescriptorTable(0, floorConstants);
        if (!MaterialBindings::SetPreviewMaterial(floorMaterial, preview.FloorConstants.Get(),
                                                  FrameConstants::g_kTEXTURE_SRV_START_INDEX, 0, 1,
                                                  preview.MappedFloorConstants))
        {
            return false;
        }
        const auto heap = FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart();
        const auto increment = FrameConstants::GetCbvIncrementSize();
        const auto defaultTexture =
            CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, TextureManager::GetDefaultTextureIndex(), increment);
        commands->SetGraphicsRootDescriptorTable(1, defaultTexture);
        commands->SetGraphicsRootDescriptorTable(6, defaultTexture);
        commands->IASetVertexBuffers(0, 1, &preview.FloorView);
        commands->DrawInstanced(preview.FloorView.SizeInBytes / preview.FloorView.StrideInBytes, 1, 0, 0);
        return true;
    }

    bool RenderPreview(PreviewState& preview, const MaterialComponent& material, UINT firstVertex = 0,
                       UINT vertexCount = 0, UINT partIndex = 0, UINT partCount = 1, const MeshData* mesh = nullptr,
                       const D3D12_VERTEX_BUFFER_VIEW* weights = nullptr, bool wireframe = false, bool showWeights = false,
                       const XMFLOAT3& wireframeColor = {}, const D3D12_VERTEX_BUFFER_VIEW* previewVertices = nullptr,
                       bool useVertexColor = false)
    {
        auto* pipeline = weights ? preview.DebugPipeline(wireframe) : preview.Pipeline(material);
        if (!pipeline)
        {
            return false;
        }
        auto* commands = GraphicsDevice::GetCommandList();
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(
            preview.Target.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (partIndex == 0)
        {
            commands->ResourceBarrier(1, &barrier);
        }
        const auto rtv = preview.RTVHeap->GetCPUDescriptorHandleForHeapStart();
        const auto dsv = preview.DSVHeap->GetCPUDescriptorHandleForHeapStart();
        const float background[4] = {0.12f, 0.13f, 0.16f, 1};
        if (partIndex == 0)
        {
            commands->ClearRenderTargetView(rtv, background, 0, nullptr);
            commands->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
        }
        commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
        const D3D12_VIEWPORT viewport = {0, 0, static_cast<float>(preview.Size), static_cast<float>(preview.Size),
                                         0, 1};
        const D3D12_RECT scissor = {0, 0, static_cast<LONG>(preview.Size), static_cast<LONG>(preview.Size)};
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &scissor);
        ScenePasses::BeginPass(ShaderPipelines::GetModelRootSignature(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        auto* lights =
            reinterpret_cast<XMFLOAT4*>(preview.MappedLights + GraphicsDevice::GetFrameIndex() * constantBytes);
        memset(lights, 0, constantBytes);
        lights[0] = {-0.5f, 0.7f, -0.8f, 0};
        lights[1] = {1.0f, 0.96f, 0.9f, preview.LightIntensity};
        lights[4] = {1, 0, 0, 0};
        lights[5] = lights[0];
        lights[5 + RendererState::g_kMAX_SHADER_LIGHTS] = lights[1];
        // common.hlsl の LightParams と同じく、4つのベクトル配列の後に行列配列を置く。
        constexpr size_t shadowDataOffset = 5 + 8 * RendererState::g_kMAX_SHADER_LIGHTS;
        constexpr size_t flagsOffset = shadowDataOffset + RendererState::g_kMAX_SHADER_LIGHTS;
        lights[shadowDataOffset] = {-1, 0, 0, 0}; // スタジオライトにはシーンのシャドウマップがない。
        lights[flagsOffset] = {1, 1, 0, 0};       // 不透明パスとフォワードパスで物理ライティングを有効にする。
        XMFLOAT4 toonStyle[LiveToonStyle::kVectorCount];
        LiveToonStyle::Write(toonStyle);
        // 末尾から：HeightFogParams(5) → TextureSamplingParams(1) → ReflectionProbe(8 * 2) → LiveToonStyle(10)。
        // プレビューはアップスケールしないので TextureSamplingParams は memset の 0（バイアス無し）のまま。
        // 高さフォグも 0（無効）のまま。
        constexpr size_t toonStyleOffset =
            RendererState::g_kLIGHT_CB_FLOAT4_COUNT - 5 - 1 - 8 * 2 - LiveToonStyle::kVectorCount;
        std::copy(std::begin(toonStyle), std::end(toonStyle), lights + toonStyleOffset);
        commands->SetGraphicsRootConstantBufferView(2, preview.Lights->GetGPUVirtualAddress() +
                                                           GraphicsDevice::GetFrameIndex() * constantBytes);
        // 独立したプレビューシーンのため、影とレイのフラグをゼロにする。
        const auto zeroAddress = preview.Lights->GetGPUVirtualAddress() +
                                 GraphicsDevice::GetFrameIndex() * constantBytes + constantBytes - 256;
        commands->SetGraphicsRootConstantBufferView(5, zeroAddress);
        auto* optics =
            reinterpret_cast<XMFLOAT4*>(preview.MappedOpticsGlobals + GraphicsDevice::GetFrameIndex() * 2816);
        memset(optics, 0, 2816);
        if (preview.IsStudio())
        {
            // x：環境マップ（IBL）を使う。ガラスも背景のスカイボックスを透過して見せる。
            const bool environmentReady = preview.EnvironmentTexture >= 0;
            optics[1] = {environmentReady ? 1.0f : 0.0f, preview.LightIntensity,
                         static_cast<float>(preview.Shape + 1), 1.0f};
            if (MaterialValidation::Enabled() && ImGui::GetFrameCount() <= 4)
            {
                WriteGraphicsLog("Material preview draw: frame=%d light=%.3f environment=%d material=%llu\n",
                                 ImGui::GetFrameCount(), preview.LightIntensity, environmentReady ? 1 : 0,
                                 material.RuntimeHandle);
            }
        }
        commands->SetGraphicsRootConstantBufferView(17, preview.OpticsGlobals->GetGPUVirtualAddress() +
                                                            GraphicsDevice::GetFrameIndex() * 2816);
        commands->SetGraphicsRootConstantBufferView(26, zeroAddress);
        commands->SetGraphicsRootConstantBufferView(27, zeroAddress);
        const auto heap = FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart();
        const auto increment = FrameConstants::GetCbvIncrementSize();
        // t6：スタジオはスカイボックスの HDR で常に IBL を当てる。サムネイル等は環境光なし（既定テクスチャ）。
        int environment = TextureManager::GetDefaultTextureIndex();
        if (preview.IsStudio() && preview.EnvironmentTexture >= 0)
        {
            environment = preview.EnvironmentTexture;
        }
        commands->SetGraphicsRootDescriptorTable(7, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, environment, increment));
        if (preview.IsStudio() && partIndex == 0)
        {
            DrawStudioBackground(preview); // 失敗時は Error に理由が入り、物体だけを描く。
        }
        commands->SetPipelineState(pipeline);
        auto constants = PreviewCameraConstants(preview);
        constants.MaterialPadding = showWeights ? 1.0f : 0.0f;
        if (wireframe)
        {
            // The preview debug shader uses the outline color slot for its wireframe tint.
            constants.ToonOutlineColor = {wireframeColor.x, wireframeColor.y, wireframeColor.z, 1.0f};
        }
        WriteMaterialDrawConstants(preview, material, constants);
        const auto drawConstants = FrameConstants::AllocateTransientConstantBuffer(constants);
        if (!drawConstants.ptr)
        {
            preview.Error = "Preview frame constant budget exhausted";
            const auto restore = CD3DX12_RESOURCE_BARRIER::Transition(
                preview.Target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &restore);
            return false;
        }
        commands->SetGraphicsRootDescriptorTable(0, drawConstants);
        if (preview.PreviewConstants)
        {
            if (!MaterialBindings::SetPreviewMaterial(material, preview.PreviewConstants.Get(), preview.TextureBase,
                                                      partIndex, partCount, preview.MappedPreviewConstants, useVertexColor))
            {
                const auto restore =
                    CD3DX12_RESOURCE_BARRIER::Transition(preview.Target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                commands->ResourceBarrier(1, &restore);
                return false;
            }
        }
        else
        {
            MaterialBindings::SetMaterial(g_kINVALID_ENTITY, material);
        }
        int albedo = TextureManager::GetDefaultTextureIndex();
        int normal = albedo;
        if (material.TextureID >= 0)
        {
            albedo = material.TextureID;
        }
        if (material.NormalMapID >= 0)
        {
            normal = material.NormalMapID;
        }
        commands->SetGraphicsRootDescriptorTable(1, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, albedo, increment));
        commands->SetGraphicsRootDescriptorTable(6, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, normal, increment));
        if (mesh)
        {
            commands->IASetVertexBuffers(0, 1, &mesh->VertexBufferView);
            if (weights)
            {
                commands->IASetVertexBuffers(1, 1, weights);
            }
            commands->IASetIndexBuffer(&mesh->IndexBufferView);
            commands->DrawIndexedInstanced(mesh->IndexCount, 1, 0, 0, 0);
        }
        else
        {
            const auto& view = previewVertices ? *previewVertices : preview.Views[preview.Shape];
            commands->IASetVertexBuffers(0, 1, &view);
            commands->IASetIndexBuffer(nullptr);
            commands->DrawInstanced(vertexCount ? vertexCount : view.SizeInBytes / view.StrideInBytes, 1, firstVertex, 0);
        }
        barrier = CD3DX12_RESOURCE_BARRIER::Transition(preview.Target.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (partIndex + 1 == partCount)
        {
            commands->ResourceBarrier(1, &barrier);
        }
        return true;
    }

} // 名前空間

void MaterialPreview::Render()
{
    if (!preview.Visible || !preview.Material || !preview.Initialize())
    {
        return;
    }
    auto& runtime = MaterialManager::GetRuntime(preview.Material);
    if (preview.NeuralPreview && NeuralBrdf::Render(preview.Target.Get(), PreviewState::NeuralUavIndex,
                                                   runtime.Editing, preview.Yaw, preview.Pitch, preview.Distance,
                                                   preview.LightIntensity))
    {
        return;
    }
    for (int texture : runtime.TextureDescriptors)
    {
        if (texture >= 0)
        {
            TextureManager::TouchTexture(texture);
        }
    }
    if (preview.EnvironmentTexture >= 0)
    {
        TextureManager::TouchTexture(preview.EnvironmentTexture); // ストリーミングで高解像度のミップを保つ。
    }
    MaterialManager::MarkUsed(runtime);
    const auto vertices = preview.DisplacementView(runtime.Editing);
    RenderPreview(preview, runtime.Binding, 0, 0, 0, 1, nullptr, nullptr, false, false, {}, &vertices);
}

void MaterialPreview::Shutdown()
{
    NeuralBrdf::Shutdown();
    preview = PreviewState{};
    std::lock_guard lock(thumbnailPipelineMutex);
    thumbnailPipelines = {};
    thumbnailPipelineFormat = DXGI_FORMAT_UNKNOWN;
}

ID3D12Resource* MaterialPreview::GetTarget()
{
    return preview.Target.Get();
}

void MaterialPreview::SetMesh(Mesh mesh)
{
    preview.Shape = static_cast<int>(mesh);
}

void MaterialPreview::SetLightIntensity(float intensity)
{
    preview.LightIntensity = clamp(intensity, 0.0f, 5.0f);
}

struct ThumbnailPreviewContext::Impl
{
    PreviewState State;
    bool GeometryUploaded = false;
    UINT MaterialSlots = 1;
};

struct AnimationPreviewContext::Impl
{
    PreviewState State;
    UINT MaterialCount = 1;
    float Radius = 1.0f;
    ComPtr<ID3D12Resource> Weights;
    size_t WeightCount = 0;
    int WeightBone = -2;
};

AnimationPreviewContext::AnimationPreviewContext() : m_Impl(make_unique<Impl>()) {}

AnimationPreviewContext::~AnimationPreviewContext() = default;

bool AnimationPreviewContext::Initialize(UINT size, UINT descriptorIndex, UINT materialCount)
{
    auto& state = m_Impl->State;
    state.Size = size;
    state.SrvIndex = descriptorIndex;
    state.TextureBase = FrameConstants::g_kTEXTURE_SRV_START_INDEX;
    if (!state.Initialize())
    {
        return false;
    }
    m_Impl->MaterialCount = max(1u, materialCount);
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto description =
        CD3DX12_RESOURCE_DESC::Buffer(RendererState::g_kPBR_CB_ALIGNED_SIZE * RendererState::g_kFRAME_COUNT *
                                      static_cast<UINT64>(m_Impl->MaterialCount));
    state.MappedPreviewConstants = nullptr;
    if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                    D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                                    IID_PPV_ARGS(&state.PreviewConstants))) ||
        FAILED(state.PreviewConstants->Map(0, nullptr, reinterpret_cast<void**>(&state.MappedPreviewConstants))))
    {
        state.Error = "アニメーションプレビューのマテリアルバッファを作成できません";
        return false;
    }
    return true;
}

void AnimationPreviewContext::FrameModel(const XMFLOAT3& center, const XMFLOAT3& extents)
{
    auto& state = m_Impl->State;
    state.ModelOrigin = center;
    state.Center = {};
    m_Impl->Radius = max(0.01f, sqrtf(extents.x * extents.x + extents.y * extents.y + extents.z * extents.z));
    const auto fit = FitThumbnailCamera(m_Impl->Radius);
    state.Distance = fit.Distance;
    state.Near = fit.Near;
    state.Far = fit.Far;
    state.Yaw = 0.0f;
    state.Pitch = 0.12f;
}

void AnimationPreviewContext::Orbit(float yaw, float pitch, float zoom)
{
    auto& state = m_Impl->State;
    state.Yaw += yaw;
    state.Pitch = clamp(state.Pitch + pitch, -1.4f, 1.4f);
    state.Distance = clamp(state.Distance * expf(-zoom * 0.15f), m_Impl->Radius * 0.25f, m_Impl->Radius * 30.0f);
}

float AnimationPreviewContext::ViewAngleDegrees(int axis) const
{
    const auto& state = m_Impl->State;
    if (axis == 3)
    {
        return XMConvertToDegrees(-state.Pitch);
    }
    const float yaw = XMConvertToDegrees(remainderf(state.Yaw, XM_2PI));
    if (axis == 1)
    {
        return yaw;
    }
    if (axis == 2)
    {
        return -yaw;
    }
    return fabsf(yaw);
}

void AnimationPreviewContext::Pan(float horizontal, float vertical)
{
    auto& state = m_Impl->State;
    const float scale = 2.0f * state.Distance * tanf(XM_PIDIV4 * 0.5f);
    const float yawSin = sinf(state.Yaw);
    const float yawCos = cosf(state.Yaw);
    const float pitchSin = sinf(state.Pitch);
    state.Center.x -= scale * (horizontal * yawCos + vertical * yawSin * pitchSin);
    state.Center.y += scale * vertical * cosf(state.Pitch);
    state.Center.z += scale * (-horizontal * yawSin + vertical * yawCos * pitchSin);
}

const string& AnimationPreviewContext::Error() const
{
    return m_Impl->State.Error;
}

bool AnimationPreviewContext::ProjectPoint(const XMFLOAT3& point, XMFLOAT2& uv) const
{
    const auto camera = PreviewCameraConstants(m_Impl->State);
    const auto transform = XMMatrixTranspose(camera.World) * XMMatrixTranspose(camera.View) *
                           XMMatrixTranspose(camera.Projection);
    XMFLOAT4 clip{};
    XMStoreFloat4(&clip, XMVector3Transform(XMLoadFloat3(&point), transform));
    if (clip.w <= 0.0f || clip.z > clip.w)
    {
        return false;
    }
    uv = {clip.x / clip.w * 0.5f + 0.5f, 0.5f - clip.y / clip.w * 0.5f};
    return std::isfinite(uv.x) && std::isfinite(uv.y);
}

bool AnimationPreviewContext::Render(AnimationModelResource& model, const vector<MaterialComponent>& materials,
                                     bool wireframe, const XMFLOAT3& wireframeColor, int weightBone)
{
    auto& state = m_Impl->State;
    if (!state.Target || materials.size() != model.GetMeshCount() || materials.size() > m_Impl->MaterialCount)
    {
        return false;
    }
    const bool debug = wireframe || weightBone >= 0;
    vector<UINT> meshes;
    for (UINT index = 0; index < model.GetMeshCount(); ++index)
    {
        const auto& mesh = model.GetMeshData(index);
        if (mesh.IndexCount == 0 || !mesh.VertexBuffer || !mesh.IndexBuffer)
        {
            continue;
        }
        if (!(debug ? state.DebugPipeline(wireframe) : state.Pipeline(materials[index])))
        {
            return false;
        }
        meshes.push_back(index);
    }
    if (meshes.empty())
    {
        state.Error = "プレビューできるメッシュがありません";
        return false;
    }
    vector<D3D12_VERTEX_BUFFER_VIEW> weightViews;
    if (debug)
    {
        size_t count = 0;
        for (UINT index : meshes)
        {
            count += model.GetSkinInputVertices(index).size();
        }
        if (!m_Impl->Weights || m_Impl->WeightBone != weightBone || m_Impl->WeightCount != count)
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto desc = CD3DX12_RESOURCE_DESC::Buffer(max<size_t>(count, 1) * sizeof(float));
            ComPtr<ID3D12Resource> buffer;
            if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(
                    &heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                    IID_PPV_ARGS(&buffer))))
            {
                state.Error = "ウェイト描画バッファを作成できません";
                return false;
            }
            float* values = nullptr;
            const CD3DX12_RANGE readRange(0, 0);
            if (FAILED(buffer->Map(0, &readRange, reinterpret_cast<void**>(&values))))
            {
                state.Error = "ウェイト描画バッファに書き込めません";
                return false;
            }
            for (UINT index : meshes)
            {
                for (const auto& vertex : model.GetSkinInputVertices(index))
                {
                    float weight = 0.0f;
                    for (int influence = 0; influence < 4; ++influence)
                    {
                        if (vertex.BoneIndices[influence] == weightBone)
                        {
                            weight += vertex.BoneWeights[influence];
                        }
                    }
                    *values++ = weight;
                }
            }
            buffer->Unmap(0, nullptr);
            if (m_Impl->Weights && !GraphicsDevice::WaitForGpuIdle())
            {
                state.Error = "ウェイト描画バッファを更新できません";
                return false;
            }
            m_Impl->Weights = move(buffer);
            m_Impl->WeightBone = weightBone;
            m_Impl->WeightCount = count;
        }
        auto address = m_Impl->Weights->GetGPUVirtualAddress();
        for (UINT index : meshes)
        {
            const auto bytes = static_cast<UINT>(model.GetSkinInputVertices(index).size() * sizeof(float));
            weightViews.push_back({address, bytes, sizeof(float)});
            address += bytes;
        }
    }
    auto* commands = GraphicsDevice::GetCommandList();
    model.DispatchGpuSkinning(commands);
    for (UINT part = 0; part < meshes.size(); ++part)
    {
        const UINT index = meshes[part];
        const auto& mesh = model.GetMeshData(index);
        const auto& material = materials[index];
        for (int texture : {material.TextureID, material.NormalMapID, material.MetallicRoughnessID,
                            material.AOTextureID, material.EmissiveTextureID, material.HeightTextureID})
        {
            if (texture >= 0)
            {
                TextureManager::TouchTexture(texture);
            }
        }
        auto transition =
            CD3DX12_RESOURCE_BARRIER::Transition(mesh.VertexBuffer.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                 D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        commands->ResourceBarrier(1, &transition);
        const bool rendered = RenderPreview(state, material, 0, 0, part, static_cast<UINT>(meshes.size()), &mesh,
                                            debug ? &weightViews[part] : nullptr, wireframe, weightBone >= 0,
                                            wireframeColor);
        transition = CD3DX12_RESOURCE_BARRIER::Transition(mesh.VertexBuffer.Get(),
                                                          D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER,
                                                          D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commands->ResourceBarrier(1, &transition);
        if (!rendered)
        {
            return false;
        }
    }
    return true;
}

ThumbnailPreviewContext::ThumbnailPreviewContext() : m_Impl(std::make_unique<Impl>()) {}

ThumbnailPreviewContext::~ThumbnailPreviewContext() = default;

bool ThumbnailPreviewContext::Initialize(UINT size, UINT descriptorIndex)
{
    auto& state = m_Impl->State;
    state.Size = size;
    state.SrvIndex = descriptorIndex; // マテリアルエディター以外の番号なので、スカイ / 床 / IBL は付かない。
    const auto sphereFit = FitThumbnailCamera(1.0f);
    state.Distance = sphereFit.Distance;
    state.Near = sphereFit.Near;
    state.Far = sphereFit.Far;
    if (!state.Initialize())
    {
        return false;
    }
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto description =
        CD3DX12_RESOURCE_DESC::Buffer(RendererState::g_kPBR_CB_ALIGNED_SIZE * RendererState::g_kFRAME_COUNT);
    state.MappedPreviewConstants = nullptr;
    return SUCCEEDED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                          D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                                          IID_PPV_ARGS(&state.PreviewConstants))) &&
           SUCCEEDED(state.PreviewConstants->Map(0, nullptr, reinterpret_cast<void**>(&state.MappedPreviewConstants)));
}

bool ThumbnailPreviewContext::PreparePipelines(const MaterialComponent& material,
                                               const std::vector<ThumbnailPreviewPart>& parts)
{
    auto& state = m_Impl->State;
    if (parts.empty())
    {
        return state.Pipeline(material) != nullptr;
    }
    for (const auto& part : parts)
    {
        if (!state.Pipeline(part.Material))
        {
            return false;
        }
    }
    return true;
}

bool ThumbnailPreviewContext::Render(const MaterialComponent& material, const std::vector<StaticModelVertex>& geometry,
                                     const std::vector<ThumbnailPreviewPart>& parts)
{
    auto& state = m_Impl->State;
    if (!geometry.empty() && !m_Impl->GeometryUploaded)
    {
        XMFLOAT3 low = geometry.front().Position;
        XMFLOAT3 high = low;
        for (const auto& vertex : geometry)
        {
            const auto p = vertex.Position;
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z))
            {
                return false;
            }
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
        state.Center = {(low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f, (low.z + high.z) * 0.5f};
        const float x = (high.x - low.x) * 0.5f, y = (high.y - low.y) * 0.5f, z = (high.z - low.z) * 0.5f;
        const auto fit = FitThumbnailCamera(std::sqrt(x * x + y * y + z * z));
        if (!fit.Valid || geometry.size() > UINT_MAX / sizeof(StaticModelVertex))
        {
            return false;
        }
        state.Distance = fit.Distance;
        state.Near = fit.Near;
        state.Far = fit.Far;
        const UINT bytes = static_cast<UINT>(geometry.size() * sizeof(StaticModelVertex));
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(bytes);
        state.Vertices[0].Reset();
        if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                                        IID_PPV_ARGS(&state.Vertices[0]))))
        {
            return false;
        }
        void* mapped = nullptr;
        if (FAILED(state.Vertices[0]->Map(0, nullptr, &mapped)))
        {
            return false;
        }
        memcpy(mapped, geometry.data(), bytes);
        state.Vertices[0]->Unmap(0, nullptr);
        state.Views[0] = {state.Vertices[0]->GetGPUVirtualAddress(), bytes, sizeof(StaticModelVertex)};
        m_Impl->GeometryUploaded = true;
    }
    if (parts.empty())
    {
        return RenderPreview(state, material);
    }
    const UINT count = static_cast<UINT>(parts.size());
    if (m_Impl->MaterialSlots != count)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto description = CD3DX12_RESOURCE_DESC::Buffer(
            RendererState::g_kPBR_CB_ALIGNED_SIZE * RendererState::g_kFRAME_COUNT * static_cast<UINT64>(count));
        state.PreviewConstants.Reset();
        state.MappedPreviewConstants = nullptr;
        if (FAILED(GraphicsDevice::GetDevice()->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                                        IID_PPV_ARGS(&state.PreviewConstants))) ||
            FAILED(state.PreviewConstants->Map(0, nullptr, reinterpret_cast<void**>(&state.MappedPreviewConstants))))
        {
            return false;
        }
        m_Impl->MaterialSlots = count;
    }
    // パス記録前にパイプラインを解決し、マテリアル失敗時にターゲットが描画途中で残るのを防ぐ。
    for (const auto& part : parts)
    {
        if (!state.Pipeline(part.Material))
        {
            return false;
        }
    }
    for (UINT index = 0; index < count; ++index)
    {
        const auto& part = parts[index];
        if (!RenderPreview(state, part.Material, part.FirstVertex, part.VertexCount, index, count, nullptr, nullptr,
                           false, false, {}, nullptr, part.UseVertexColor))
        {
            return false;
        }
    }
    return true;
}

ID3D12Resource* ThumbnailPreviewContext::GetTarget() const
{
    return m_Impl->State.Target.Get();
}

uint64_t ThumbnailPreviewContext::MemoryBytes() const
{
    const auto& state = m_Impl->State;
    uint64_t bytes = 0;
    const auto add = [&bytes](const ComPtr<ID3D12Resource>& resource) {
        if (!resource)
        {
            return;
        }
        const auto description = resource->GetDesc();
        bytes += GraphicsDevice::GetDevice()->GetResourceAllocationInfo(0, 1, &description).SizeInBytes;
    };
    add(state.Target);
    add(state.Depth);
    add(state.Lights);
    add(state.OpticsGlobals);
    add(state.PreviewConstants);
    for (const auto& buffer : state.Vertices)
    {
        add(buffer);
    }
    return bytes;
}





