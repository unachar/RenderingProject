#include "pch.h"
#include "dxccompiler.h"
#include "noisecachebindings.h"
#include "materialmanager.h"
#include "gpudrivenrenderer.h"
#include "meshlets/meshletmanager.h"
#include "meshshader/meshshaderrenderer.h"
#include "indirectcommand.h"
#include "gpudrivenvalidation.h"
#include "gpuscene/gpuscene.h"
#include "gpuscene/gpuscenebuffer.h"
#include "staticmodel.h"
#include "modelmanager.h"
#include "graphicsdevice.h"
#include "rendergraph.h"
#include "renderprofiler.h"
#include "renderconfiguration.h"
#include "renderersettings.h"
#include "rendertypes.h"
#include "frameconstants.h"
#include "shaderpipelines.h"
#include "psomanager.h"
#include "persistentpsocache.h"
#include "envflags.h"
#include "componentmanager.h"
#include "vertexdeformation.h"
#include "proceduralcomponents.h"
#include "terraindetailsettings.h"
#include "texturemanager.h"
#include "camera.h"
#include "rendercapture.h"
#include "graphicslog.h"
#include "scenedepth.h"
#include "visibility/gpuvisibility.h"
#include "virtualgeometry/virtualgeometrydebug.h"
#include "virtualgeometry/virtualgeometrytraversal.h"
#include "virtualgeometry/virtualgeometrymeshnodes.h"
#include "occlusionculling.h"
#include "cpuculling.h"
#include "lightingresources.h"
#include "materialgraphshader.h"
#include <future>
#include <unordered_set>
#include <unordered_map>

namespace
{
    constexpr uint32_t OpaqueInstanceFlag = 4;
    // These one-pass draw graphs use seven resources, plus two for Work Graphs.
    constexpr size_t DrawGraphResourceCapacity = 9;

    struct FrameBuffers
    {
        GpuSceneBuffer Visible, Count, Commands;
        ComPtr<ID3D12Resource> Feedback;
        uint64_t FeedbackFence = 0;
    };

    struct DisplayDetailBuild
    {
        ComPtr<ID3D12Device> Device;
        ComPtr<ID3D12RootSignature> OpaqueRoot;
        bool Raster = false;
        ComPtr<ID3D12PipelineState> Main, Mask, ComputeMask;
    };

    struct State
    {
        struct PrimitiveRange
        {
            uint32_t FirstVertex = 0, VertexCapacity = 0, FirstIndex = 0, IndexCapacity = 0;
            uint64_t SourceKey = 0;
        };

        unordered_map<uint32_t, PrimitiveRange> PrimitiveRanges;
        vector<PrimitiveRange> FreePrimitiveRanges;
        uint64_t LastGeometryUploadBytes = 0;
        bool Enabled = true;
        bool Active = false;
        bool Failed = false;
        bool PreviousCompatible = false;
        array<FrameBuffers, GpuSceneBuffer::FrameCount> Frames;
        GpuSceneBuffer Vertices, Indices, Geometry;
        vector<StaticModelVertex> CpuVertices;
        vector<uint32_t> CpuIndices;
        vector<GPUDrivenGeometryData> CpuGeometry;
        GpuSceneUploadRanges NewVertices, NewIndices;
        vector<uint32_t> NewGeometry;
        unordered_map<uint64_t, vector<uint32_t>> GeometryMeshIDs;
        unordered_map<uint32_t, vector<uint32_t>> EntityTextures;
        unordered_map<uint32_t, uint32_t> TextureUsers;
        ComPtr<ID3D12RootSignature> ComputeRoot, OpaqueRoot, ResetRoot;
        ComPtr<ID3D12PipelineState> ResetPSO, CompactPSO, GeneratePSO, OpaquePSO, OccluderPSO;
        ComPtr<ID3D12CommandSignature> Signature;
        ComPtr<ID3D12PipelineState> VisibilityPSO, VisibilityResolvePSO, IndexedVelocityPSO;
        uint32_t Slots = 0, Meshes = 0, Calls = 0, FrameIndex = 0;
        double SubmissionMs = 0;
        double CpuOpaqueMs = 0, GpuOpaqueMs = 0;
        bool DebugReadback = false;
        uint32_t DebugCount = 0;
        vector<GPUIndirectDrawCommand> DebugCommands;
        GPUDrivenRenderer::OverflowStatistics Overflow;
        uint64_t LatestFeedbackFence = 0;
        // 表示解像度のマテリアル再評価（ResolveDisplayMaterialDetail）。初回の使用時にコンパイルする。
        // Only one cold DXC/driver job at a time: the two variants can each
        // need several GiB. Its lifetime is the device, not the current scene.
        std::future<DisplayDetailBuild> PendingDisplayDetail;
        ComPtr<ID3D12PipelineState> DisplayDetailPSO;
        bool DisplayDetailCompileAttempted = false;
        // ラスター版：深度マスク（全画面 / SM 6.10 深度 UAV コンピュート）と、描き直した三角形 ID を読む合成。三角形 ID は VisibilityPSO で描く
        ComPtr<ID3D12PipelineState> DisplayDetailMaskPSO, DisplayDetailMaskComputePSO, DisplayDetailRasterPSO;
        bool DisplayDetailRasterCompileAttempted = false;
        // ラスター版の描き先（表示解像度）。大きさが変わったら作り直し、古いものは GPU が使い終わってから捨てる
        ComPtr<ID3D12Resource> DisplayIds, DisplayDepth;
        bool DisplayDepthHasUav = false;
        D3D12_RESOURCE_STATES DisplayIdsState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        ComPtr<ID3D12DescriptorHeap> DisplayIdsRtvHeap, DisplayDepthDsvHeap;
        vector<pair<uint64_t, ComPtr<ID3D12Resource>>> RetiredDisplayTargets;
        // このフレームの Visibility 解決で使ったカメラ（Visibility バッファの三角形と同じ投影で再評価する）
        ConstantBuffer3D LastResolveConstants{};
        bool VisibilityResolvedThisFrame = false;
    };

    State& Data()
    {
        static State state;
        return state;
    }

    FrameBuffers& Frame()
    {
        return Data().Frames.at(Data().FrameIndex);
    }

    void Check(HRESULT result)
    {
        if (FAILED(result))
        {
            WriteGraphicsLog("GPU driven pipeline HRESULT: 0x%08X\n", result);
            RenderCapture::ReportGraphicsErrors();
            throw runtime_error("GPU driven pipeline creation failed");
        }
    }

    void Root(ID3D12Device* device, CD3DX12_ROOT_SIGNATURE_DESC& description, ComPtr<ID3D12RootSignature>& output)
    {
        ComPtr<ID3DBlob> blob, error;
        HRESULT result = D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &error);
        if (FAILED(result) && error)
        {
            WriteGraphicsLog("GPU driven root: %s\n", static_cast<const char*>(error->GetBufferPointer()));
        }
        Check(result);
        Check(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&output)));
    }

    ComPtr<ID3DBlob> Shader(const char* path)
    {
        ComPtr<ID3DBlob> blob;
        ShaderDescription description{};
        description.csoPath = path;
        description.ppBlob = blob.GetAddressOf();
        if (!ShaderPipelines::LoadShaderBlob(description))
        {
            throw runtime_error("GPU driven shader missing");
        }
        return blob;
    }

    void Compute(ID3D12Device* device, ID3D12RootSignature* root, const char* path, ComPtr<ID3D12PipelineState>& output)
    {
        auto shader = Shader(path);
        D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
        description.pRootSignature = root;
        description.CS = {shader->GetBufferPointer(), shader->GetBufferSize()};
        Check(PersistentPsoCache::Compute(device, description, output));
    }

    void Initialize()
    {
        auto& state = Data();
        if (state.Signature)
        {
            return;
        }
        GPUDrivenValidation::Trace("indirect pipeline initialization begin");
        WriteGraphicsLog("Step: GPU driven pipelines\n");
        auto* device = GraphicsDevice::GetDevice();
        CD3DX12_ROOT_PARAMETER reset;
        reset.InitAsUnorderedAccessView(0);
        CD3DX12_ROOT_SIGNATURE_DESC resetDescription(1, &reset);
        Root(device, resetDescription, state.ResetRoot);
        Compute(device, state.ResetRoot.Get(), "shader/hlsl/build/GPUDrivenResetCS.cso", state.ResetPSO);

        CD3DX12_ROOT_PARAMETER compute[7];
        for (uint32_t i = 0; i < 4; ++i)
        {
            compute[i].InitAsShaderResourceView(i);
        }
        compute[4].InitAsUnorderedAccessView(0);
        compute[5].InitAsUnorderedAccessView(1);
        compute[6].InitAsConstants(3, 0);
        CD3DX12_ROOT_SIGNATURE_DESC computeDescription(_countof(compute), compute);
        Root(device, computeDescription, state.ComputeRoot);
        Compute(device, state.ComputeRoot.Get(), "shader/hlsl/build/GPUDrivenCompactCS.cso", state.CompactPSO);
        Compute(device, state.ComputeRoot.Get(), "shader/hlsl/build/GenerateIndirectCommandsCS.cso", state.GeneratePSO);
        GPUDrivenValidation::Trace("indirect compute pipelines ready");

        CD3DX12_DESCRIPTOR_RANGE constants, textures;
        constants.Init(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, 1, 0);
        textures.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, FrameConstants::g_kMAX_SRVS, 0, 1);
        CD3DX12_ROOT_PARAMETER opaque[21];
        opaque[0].InitAsConstants(1, 4); // このインデックスはコマンドシグネチャの契約の一部。
        opaque[1].InitAsDescriptorTable(1, &constants);
        opaque[2].InitAsShaderResourceView(30);
        opaque[3].InitAsShaderResourceView(31);
        opaque[4].InitAsDescriptorTable(1, &textures);
        // b5：TextureLimits（4）+ チャンク Plane の細部の調整値（TerrainDetailSettings、4 番目から 8 個）
        opaque[5].InitAsConstants(4 + TerrainDetailSettings::kConstantCount, 5);
        opaque[6].InitAsShaderResourceView(32);
        opaque[7].InitAsShaderResourceView(33);
        opaque[8].InitAsShaderResourceView(34);
        opaque[9].InitAsShaderResourceView(35);
        CD3DX12_DESCRIPTOR_RANGE visibilityInput, gbufferOutput;
        visibilityInput.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 36);
        gbufferOutput.Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, RendererState::g_kGEOMETRY_GBUFFER_COUNT, 0);
        opaque[10].InitAsDescriptorTable(1, &visibilityInput);
        opaque[11].InitAsDescriptorTable(1, &gbufferOutput);
        // ライト定数（b1）：POM セルフシャドウの主光源（GPUDrivenOpaquePS / VisibilityResolveCS）。
        opaque[12].InitAsConstantBufferView(1);
        CD3DX12_DESCRIPTOR_RANGE sceneDepth;
        sceneDepth.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 45);
        opaque[13].InitAsDescriptorTable(1, &sceneDepth);
        opaque[14].InitAsShaderResourceView(0, 15);
        opaque[15].InitAsUnorderedAccessView(0, 15);
        // mesh nodes 版（GPUDrivenMeshNodes.hlsl）：可視リスト・件数・ジオメトリ・グローバル頂点・インデックス
        for (uint32_t i = 0; i < 5; ++i)
        {
            opaque[16 + i].InitAsShaderResourceView(40 + i);
        }
        CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_ANISOTROPIC);
        sampler.MaxAnisotropy = 16;
        CD3DX12_ROOT_SIGNATURE_DESC opaqueDescription(_countof(opaque), opaque, 1, &sampler,
                                                      D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
        if (g_BindlessShaderSettings.Enabled)
        {
            opaqueDescription.Flags |= D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED;
        }
        Root(device, opaqueDescription, state.OpaqueRoot);
        auto vs = Shader("shader/hlsl/build/GPUDrivenOpaqueVS.cso");
        auto ps = Shader("shader/hlsl/build/GPUDrivenOpaquePS.cso");
        static const D3D12_INPUT_ELEMENT_DESC layout[] = {
            {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0},
            {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 32, D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0}};
        static_assert(sizeof(StaticModelVertex) == 48);
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pipeline{};
        pipeline.pRootSignature = state.OpaqueRoot.Get();
        pipeline.VS = {vs->GetBufferPointer(), vs->GetBufferSize()};
        pipeline.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
        pipeline.InputLayout = {layout, _countof(layout)};
        pipeline.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pipeline.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        pipeline.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        pipeline.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
        pipeline.SampleMask = UINT_MAX;
        pipeline.SampleDesc.Count = 1;
        pipeline.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pipeline.NumRenderTargets = RendererState::g_kGEOMETRY_GBUFFER_COUNT;
        for (uint32_t i = 0; i < RendererState::g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            pipeline.RTVFormats[i] = RendererState::GetGBufferFormat(static_cast<GBufferType>(i));
        }
        pipeline.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        WriteGraphicsLog("Step: GPU driven opaque pipeline\n");
        Check(PersistentPsoCache::Graphics(device, pipeline, state.OpaquePSO));
        {
            // マテリアルごとの専用 PSO（MaterialGraphSpecialization）。コマンドはマテリアルの区画に振り分けてから
            // 描くので、頂点シェーダーは元のまま。ピクセルシェーダーだけ専用版にした同じ設定の PSO をワーカーで作る
            const auto description = pipeline;
            ComPtr<ID3DBlob> genericPixel = ps;
            ComPtr<ID3D12RootSignature> root = state.OpaqueRoot;
            MaterialGraphSpecialization::SetPipelineFactory(
                MaterialGraphSpecialization::Pipeline::GpuDriven,
                [description, genericPixel, root](ID3DBlob* filter, ID3DBlob* pixel,
                                                  ComPtr<ID3D12PipelineState>& output) -> HRESULT {
                    auto desc = description;
                    desc.pRootSignature = root.Get();
                    if (filter)
                    {
                        desc.VS = {filter->GetBufferPointer(), filter->GetBufferSize()};
                    }
                    ID3DBlob* shader = pixel ? pixel : genericPixel.Get();
                    desc.PS = {shader->GetBufferPointer(), shader->GetBufferSize()};
                    const HRESULT result = PersistentPsoCache::Graphics(GraphicsDevice::GetDevice(), desc, output);
                    if (SUCCEEDED(result) && pixel)
                    {
                        // mesh nodes の区画（VGRaster[k]）にも同じ専用 PS を組み込めるよう登録する
                        VirtualGeometryMeshNodes::RegisterSpecializedPixel(output.Get(), pixel);
                    }
                    return result;
                });
        }
        auto compile = [](const wchar_t* file, const char* target, ComPtr<ID3DBlob>& code) {
            ComPtr<ID3DBlob> errors;
            const HRESULT hr =
                D3DCompileFromFile(file, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, "main", target,
                                   D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
            if (FAILED(hr) && errors)
            {
                WriteGraphicsLog("GPU visibility shader: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
            }
            return SUCCEEDED(hr);
        };
        {
            ComPtr<ID3DBlob> ps, cs, visibilityVS, velocityVS, velocityPS, nodePixel;
            // mesh nodes 版：メッシュシェーダーとは SM6 の DXIL でしか組めないため、SM6 版のピクセルシェーダーを作る
            ComPtr<ID3DBlob> nodeVelocityPixel;
            ComPtr<ID3DBlob> nodeVisibilityPixel, nodeOccluderPixel;
            if (compile(L"shader/hlsl/GPUDrivenOpaquePS.hlsl", "ps_6_5", nodePixel) &&
                compile(L"shader/hlsl/VelocityGeometryPS.hlsl", "ps_6_5", nodeVelocityPixel) &&
                compile(L"shader/hlsl/GPUDrivenVisibilityPS.hlsl", "ps_6_5", nodeVisibilityPixel) &&
                compile(L"shader/hlsl/GPUOccluderPS.hlsl", "ps_6_5", nodeOccluderPixel))
            {
                VirtualGeometryMeshNodes::ConfigureGpuDriven(
                    state.OpaqueRoot.Get(), nodePixel.Get(), nodeVelocityPixel.Get(), nodeVisibilityPixel.Get(),
                    RendererState::GetGBufferFormat(GBufferType::VISIBILITY), nodeOccluderPixel.Get());
            }
            // The material VM uses fwidth in compute (SM 6.6), even with descriptor tables.
            // On older devices, leave both triangle-ID PSOs unset: Prepare and
            // GenerateGBuffer then use the existing packed visibility producer/consumer pair.
            D3D12_FEATURE_DATA_SHADER_MODEL resolveModel{D3D_SHADER_MODEL_6_6};
            const bool canResolveTriangles =
                SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &resolveModel, sizeof(resolveModel))) &&
                resolveModel.HighestShaderModel >= D3D_SHADER_MODEL_6_6;
            if (canResolveTriangles &&
                compile(L"shader/hlsl/GPUDrivenOpaqueVS.hlsl", "vs_6_5", visibilityVS) &&
                compile(L"shader/hlsl/GPUDrivenVisibilityPS.hlsl", "ps_6_5", ps) &&
                compile(L"shader/hlsl/GPUDrivenVisibilityResolveCS.hlsl", "cs_6_6", cs))
            {
                auto p = pipeline;
                p.NumRenderTargets = 1;
                for (auto& format : p.RTVFormats)
                {
                    format = DXGI_FORMAT_UNKNOWN;
                }
                p.VS = {visibilityVS->GetBufferPointer(), visibilityVS->GetBufferSize()};
                p.RTVFormats[0] = RendererState::GetGBufferFormat(GBufferType::VISIBILITY);
                p.PS = {ps->GetBufferPointer(), ps->GetBufferSize()};
                PersistentPsoCache::Graphics(device, p, state.VisibilityPSO);
                D3D12_COMPUTE_PIPELINE_STATE_DESC c{};
                c.pRootSignature = state.OpaqueRoot.Get();
                c.CS = {cs->GetBufferPointer(), cs->GetBufferSize()};
                PersistentPsoCache::Compute(device, c, state.VisibilityResolvePSO);
            }
            if (compile(L"shader/hlsl/GPUDrivenVelocityVS.hlsl", "vs_6_5", velocityVS) &&
                compile(L"shader/hlsl/VelocityGeometryPS.hlsl", "ps_6_5", velocityPS))
            {
                auto p = pipeline;
                p.VS = {velocityVS->GetBufferPointer(), velocityVS->GetBufferSize()};
                p.PS = {velocityPS->GetBufferPointer(), velocityPS->GetBufferSize()};
                p.NumRenderTargets = 1;
                for (auto& format : p.RTVFormats)
                {
                    format = DXGI_FORMAT_UNKNOWN;
                }
                p.RTVFormats[0] = RendererState::GetGBufferFormat(GBufferType::VELOCITY);
                p.DepthStencilState.DepthWriteMask = D3D12_DEPTH_WRITE_MASK_ZERO;
                p.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_GREATER_EQUAL;
                PersistentPsoCache::Graphics(device, p, state.IndexedVelocityPSO);
            }
        }

        auto occluder = Shader("shader/hlsl/build/GPUOccluderPS.cso");
        pipeline.PS = {occluder->GetBufferPointer(), occluder->GetBufferSize()};
        // 深度専用シェーダーにはマテリアルの面判定がないため、安全側に寄せて裏向きの遮蔽物を除外する。
        pipeline.RasterizerState.CullMode = D3D12_CULL_MODE_BACK;
        pipeline.NumRenderTargets = 0;
        for (auto& format : pipeline.RTVFormats)
        {
            format = DXGI_FORMAT_UNKNOWN;
        }
        WriteGraphicsLog("Step: GPU driven occluder pipeline\n");
        Check(PersistentPsoCache::Graphics(device, pipeline, state.OccluderPSO));
        GPUDrivenValidation::Trace("indirect opaque pipeline ready");

        D3D12_INDIRECT_ARGUMENT_DESC arguments[2]{};
        arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
        arguments[0].Constant.RootParameterIndex = 0;
        arguments[0].Constant.Num32BitValuesToSet = 1;
        arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED;
        D3D12_COMMAND_SIGNATURE_DESC signature{};
        signature.ByteStride = sizeof(GPUIndirectDrawCommand);
        signature.NumArgumentDescs = _countof(arguments);
        signature.pArgumentDescs = arguments;
        Check(device->CreateCommandSignature(&signature, state.OpaqueRoot.Get(), IID_PPV_ARGS(&state.Signature)));
    }

    RenderGraph::ResourceHandle Import(RenderGraph& graph, const char* name, GpuSceneBuffer& buffer,
                                       D3D12_RESOURCE_STATES finalState)
    {
        RenderGraph::ImportedResource description{};
        description.Name = name;
        description.Resource = buffer.Resource();
        description.InitialState = buffer.State;
        description.HasFinalState = true;
        description.FinalState = finalState;
        buffer.State = finalState;
        return graph.ImportResource(description);
    }

    bool CompatibleMode()
    {
        return RenderConfiguration::GetRenderMode() == RenderMode::DEFERRED;
    }
} // 名前空間

void GPUDrivenRenderer::RegisterGeometry(uint32_t meshID, const StaticMeshData& mesh)
{
    auto& state = Data();
    if (meshID < state.CpuGeometry.size() && state.CpuGeometry[meshID].Ready)
    {
        MeshletManager::Register(meshID, mesh.MeshletLODs[0], state.CpuGeometry[meshID].BaseVertex);
        return;
    }
    // プロシージャル三角形リストは、元のインデックスバッファなしで CPU が合成したインデックスを供給する。
    if (!mesh.VertexBuffer || mesh.CpuVertices.size() != mesh.VertexCount ||
        mesh.CpuIndices.size() != mesh.IndexCount || !mesh.IndexCount || !mesh.VertexCount ||
        mesh.IndexBufferView.Format != DXGI_FORMAT_R32_UINT)
    {
        return;
    }
    for (uint32_t index : mesh.CpuIndices)
    {
        if (index >= mesh.VertexCount)
        {
            return;
        }
    }
    const auto address = mesh.VertexBuffer->GetGPUVirtualAddress();
    if (auto existing = state.GeometryMeshIDs.find(address); existing != state.GeometryMeshIDs.end())
    {
        for (auto previousID : existing->second)
        {
            const auto previous = state.CpuGeometry.at(previousID);
            if (previous.Ready && previous.IndexCount == mesh.IndexCount &&
                size_t(previous.BaseVertex) + mesh.VertexCount <= state.CpuVertices.size() &&
                size_t(previous.StartIndex) + mesh.IndexCount <= state.CpuIndices.size() &&
                equal(mesh.CpuIndices.begin(), mesh.CpuIndices.end(), state.CpuIndices.begin() + previous.StartIndex))
            {
                if (state.CpuGeometry.size() <= meshID)
                {
                    state.CpuGeometry.resize(size_t(meshID) + 1);
                }
                state.CpuGeometry[meshID] = previous;
                state.NewGeometry.push_back(meshID);
                existing->second.push_back(meshID);
                MeshletManager::Register(meshID, mesh.MeshletLODs[0], previous.BaseVertex);
                return;
            }
        }
    }
    const auto geometry =
        ReserveGpuDrivenGeometry(state.CpuVertices.size(), state.CpuIndices.size(), mesh.VertexCount, mesh.IndexCount);
    if (state.CpuGeometry.size() <= meshID)
    {
        state.CpuGeometry.resize(size_t(meshID) + 1);
    }
    state.NewVertices.Add(static_cast<uint32_t>(geometry.BaseVertex), mesh.VertexCount);
    state.NewIndices.Add(geometry.StartIndex, mesh.IndexCount);
    state.CpuVertices.insert(state.CpuVertices.end(), mesh.CpuVertices.begin(), mesh.CpuVertices.end());
    state.CpuIndices.insert(state.CpuIndices.end(), mesh.CpuIndices.begin(), mesh.CpuIndices.end());
    state.CpuGeometry[meshID] = geometry;
    state.NewGeometry.push_back(meshID);
    state.GeometryMeshIDs[mesh.VertexBuffer->GetGPUVirtualAddress()].push_back(meshID);
    MeshletManager::Register(meshID, mesh.MeshletLODs[0], geometry.BaseVertex);
}

void GPUDrivenRenderer::RegisterPrimitiveGeometry(uint32_t meshID, const StaticMeshData& mesh, uint32_t lod,
                                                  uint32_t baseMeshID)
{
    auto& state = Data();
    if (lod >= StaticMeshData::LodCount || (lod && !GeometryReady(baseMeshID)))
    {
        return;
    }
    const auto& indices = lod ? mesh.CpuLodIndices[lod - 1] : mesh.CpuIndices;
    const uint32_t vertexCount = lod ? 0 : mesh.VertexCount;
    const uint32_t indexCount = static_cast<uint32_t>(indices.size());
    if (mesh.CpuVertices.empty() || indices.empty() || !mesh.VirtualGeometryLODs[lod])
    {
        return;
    }
    const auto key = mesh.VirtualGeometryLODs[lod]->Key;
    auto found = state.PrimitiveRanges.find(meshID);
    if (found != state.PrimitiveRanges.end() && found->second.SourceKey == key)
    {
        const uint32_t firstVertex = lod ? state.CpuGeometry[baseMeshID].BaseVertex : found->second.FirstVertex;
        if (state.CpuGeometry[meshID].BaseVertex != int32_t(firstVertex))
        {
            state.CpuGeometry[meshID].BaseVertex = int32_t(firstVertex);
            state.NewGeometry.push_back(meshID);
            MeshletManager::Replace(meshID, mesh.MeshletLODs[lod], firstVertex);
        }
        else
        {
            MeshletManager::Register(meshID, mesh.MeshletLODs[lod], firstVertex);
        }
        return;
    }
    State::PrimitiveRange range;
    if (found != state.PrimitiveRanges.end())
    {
        range = found->second;
        if (range.VertexCapacity < vertexCount || range.IndexCapacity < indexCount)
        {
            state.FreePrimitiveRanges.push_back(range);
            range = {};
        }
    }
    if (!range.IndexCapacity)
    {
        auto free =
            find_if(state.FreePrimitiveRanges.begin(), state.FreePrimitiveRanges.end(), [&](const auto& candidate) {
                return candidate.VertexCapacity >= vertexCount && candidate.IndexCapacity >= indexCount;
            });
        if (free != state.FreePrimitiveRanges.end())
        {
            range = *free;
            state.FreePrimitiveRanges.erase(free);
        }
        else
        {
            range.VertexCapacity = vertexCount ? GpuDrivenCapacity(0, vertexCount) : 0;
            range.IndexCapacity = GpuDrivenCapacity(0, indexCount);
            const auto reservation = ReserveGpuDrivenGeometry(state.CpuVertices.size(), state.CpuIndices.size(),
                                                              range.VertexCapacity, range.IndexCapacity);
            range.FirstVertex = uint32_t(reservation.BaseVertex);
            range.FirstIndex = reservation.StartIndex;
            state.CpuVertices.resize(state.CpuVertices.size() + range.VertexCapacity);
            state.CpuIndices.resize(state.CpuIndices.size() + range.IndexCapacity);
        }
    }
    if (!lod)
    {
        copy(mesh.CpuVertices.begin(), mesh.CpuVertices.end(), state.CpuVertices.begin() + range.FirstVertex);
    }
    copy(indices.begin(), indices.end(), state.CpuIndices.begin() + range.FirstIndex);
    state.NewVertices.Add(range.FirstVertex, vertexCount);
    state.NewIndices.Add(range.FirstIndex, indexCount);
    if (state.CpuGeometry.size() <= meshID)
    {
        state.CpuGeometry.resize(size_t(meshID) + 1);
    }
    const uint32_t firstVertex = lod ? state.CpuGeometry[baseMeshID].BaseVertex : range.FirstVertex;
    state.CpuGeometry[meshID] = {range.FirstIndex, indexCount, int32_t(firstVertex), 1};
    state.NewGeometry.push_back(meshID);
    range.SourceKey = key;
    state.PrimitiveRanges[meshID] = range;
    MeshletManager::Replace(meshID, mesh.MeshletLODs[lod], firstVertex);
}

void GPUDrivenRenderer::ReleasePrimitiveGeometry(uint32_t meshID)
{
    auto& state = Data();
    const auto found = state.PrimitiveRanges.find(meshID);
    if (found == state.PrimitiveRanges.end())
    {
        return;
    }
    state.FreePrimitiveRanges.push_back(found->second);
    state.PrimitiveRanges.erase(found);
    state.CpuGeometry.at(meshID) = {};
    state.NewGeometry.push_back(meshID);
    MeshletManager::Replace(meshID, {}, 0);
}

uint64_t GPUDrivenRenderer::GeometryArenaBytes()
{
    const auto& state = Data();
    return uint64_t(state.CpuVertices.size()) * sizeof(StaticModelVertex) + uint64_t(state.CpuIndices.size()) * 4;
}

uint64_t GPUDrivenRenderer::GeometryUploadBytes()
{
    return Data().LastGeometryUploadBytes;
}

void GPUDrivenRenderer::RegisterLODGeometry(uint32_t meshID, uint32_t baseMeshID, const vector<uint32_t>& indices,
                                            const Meshlets::Asset* meshlets)
{
    auto& state = Data();
    if (GeometryReady(meshID))
    {
        if (meshlets)
        {
            MeshletManager::Register(meshID, *meshlets, state.CpuGeometry[meshID].BaseVertex);
        }
        return;
    }
    if (!GeometryReady(baseMeshID) || indices.empty())
    {
        return;
    }
    const auto base = state.CpuGeometry[baseMeshID];
    const auto reservation =
        ReserveGpuDrivenGeometry(0, state.CpuIndices.size(), 0, static_cast<uint32_t>(indices.size()));
    if (state.CpuGeometry.size() <= meshID)
    {
        state.CpuGeometry.resize(size_t(meshID) + 1);
    }
    state.CpuGeometry[meshID] = {reservation.StartIndex, reservation.IndexCount, base.BaseVertex, 1};
    state.NewIndices.Add(reservation.StartIndex, reservation.IndexCount);
    state.CpuIndices.insert(state.CpuIndices.end(), indices.begin(), indices.end());
    state.NewGeometry.push_back(meshID);
    if (meshlets)
    {
        MeshletManager::Register(meshID, *meshlets, base.BaseVertex);
    }
}

void GPUDrivenRenderer::UpdateGeometry(const StaticMeshData& mesh)
{
    if (!mesh.VertexBuffer)
    {
        return;
    }
    auto& state = Data();
    const auto found = state.GeometryMeshIDs.find(mesh.VertexBuffer->GetGPUVirtualAddress());
    if (found == state.GeometryMeshIDs.end())
    {
        return;
    }
    unordered_set<uint32_t> updatedVertices;
    for (uint32_t meshID : found->second)
    {
        const auto& geometry = state.CpuGeometry.at(meshID);
        // 登録した各 LOD は元の頂点を共有するが、リーフクラスターは個別に持つ。
        const Meshlets::Asset* asset = &mesh.MeshletLODs[0];
        for (uint32_t lod = 1; lod < StaticMeshData::LodCount; ++lod)
        {
            if (geometry.IndexCount == mesh.CpuLodIndices[lod - 1].size() &&
                geometry.StartIndex + geometry.IndexCount <= state.CpuIndices.size() &&
                equal(mesh.CpuLodIndices[lod - 1].begin(), mesh.CpuLodIndices[lod - 1].end(),
                      state.CpuIndices.begin() + geometry.StartIndex))
            {
                asset = &mesh.MeshletLODs[lod];
                break;
            }
        }
        MeshletManager::Replace(meshID, *asset, geometry.BaseVertex);
        const size_t first = static_cast<size_t>(geometry.BaseVertex);
        if (!updatedVertices.insert(static_cast<uint32_t>(first)).second)
        {
            continue;
        }
        if (first + mesh.CpuVertices.size() > state.CpuVertices.size())
        {
            throw runtime_error("GPU driven geometry update exceeds registered range");
        }
        copy(mesh.CpuVertices.begin(), mesh.CpuVertices.end(), state.CpuVertices.begin() + first);
        state.NewVertices.Add(static_cast<uint32_t>(first), static_cast<uint32_t>(mesh.CpuVertices.size()));
    }
}

// ディスプレイスメントを Nanite のメッシュシェーダー（動的テッセレーション）で描けるか。
// 静的モデルと、共有の変形メッシュを必要としないプリミティブを対象にする。
bool GPUDrivenRenderer::CanDrawNativeDisplacement(uint32_t entity)
{
    if (!MeshShaderRenderer::NativePipelineReady() || !VirtualGeometryTraversal::GetSettings().Enabled)
    {
        return false;
    }
    if (ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        return false;
    }
    if (ComponentManager::HasComponent<ProceduralMotionComponent>(entity))
    {
        const auto& motion = ComponentManager::GetComponentUnchecked<ProceduralMotionComponent>(entity);
        if (motion.Enabled && motion.Target == Procedural::MotionTarget::MeshVertices)
        {
            return false;
        }
    }
    const auto ready = [](const StaticMeshData& mesh) {
        return mesh.VirtualGeometrySettings.Enabled && mesh.VirtualGeometryLODs[0] &&
               mesh.VirtualGeometryLODs[0]->Error.empty();
    };
    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto id = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId;
        const auto* model = ModelManager::GetStaticModel(id);
        if (!model || !model->GetMeshCount())
        {
            return false;
        }
        for (UINT index = 0; index < model->GetMeshCount(); ++index)
        {
            if (!ready(model->GetMeshData(index)))
            {
                return false;
            }
        }
        return true;
    }
    if (ComponentManager::HasComponent<MeshComponent>(entity))
    {
        const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        // チャンク Plane：遠景タイル（2x2 を粗い格子で覆うリング）は従来の頂点で描く。
        // 近いタイルと所有者は、画面サイズでテッセレーションする（高さは頂点の変位 CS と同じ式。
        // 影 / DXR はタイルごとの変形済み頂点のままで、形は揃う）
        if (ComponentManager::HasComponent<TerrainChunkComponent>(entity) &&
            ComponentManager::GetComponentUnchecked<TerrainChunkComponent>(entity).PlaneLod ==
                PlaneChunkComponent::FarLod)
        {
            return false;
        }
        return !mesh.IsEnvironment && mesh.NaniteMesh && ready(*mesh.NaniteMesh);
    }
    return false;
}

bool GPUDrivenRenderer::SupportsEntity(uint32_t entity)
{
    const bool staticModel = ComponentManager::HasComponent<StaticModelComponent>(entity);
    const bool primitive = ComponentManager::HasComponent<MeshComponent>(entity) &&
                           ComponentManager::GetComponentUnchecked<MeshComponent>(entity).NaniteMesh != nullptr;
    if ((!staticModel && !primitive) || ComponentManager::HasComponent<AnimationModelComponent>(entity) ||
        !ComponentManager::HasComponent<MaterialComponent>(entity) ||
        (VertexDeformation::IsRequested(entity) && !CanDrawNativeDisplacement(entity)))
    {
        return false;
    }
    if (ComponentManager::HasComponent<MeshComponent>(entity) &&
        ComponentManager::GetComponentUnchecked<MeshComponent>(entity).IsEnvironment)
    {
        return false;
    }
    if (ComponentManager::HasComponent<NameComponent>(entity) &&
        ComponentManager::GetComponentUnchecked<NameComponent>(entity).Name == "Sky")
    {
        return false;
    }
    // インポスターを使う静的モデルも GPU Driven のまま描く。遠距離で置き換える間だけ、
    // ImpostorRenderer が GPU シーンのインスタンスにビット5を立ててメッシュ描画を省く。
    const auto& component = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
    const auto& material = MaterialManager::Resolve(component);
    for (size_t slot = 0; slot < MaterialManager::SlotCount(entity); ++slot)
    {
        const auto& section = MaterialManager::Resolve(component, slot);
        const bool sectionPbr =
            section.ShaderClassMode == MaterialMode::Manual && section.ShaderClass == ShaderClass::PBR;
        const bool sectionAutomatic = staticModel && section.ShaderClassMode == MaterialMode::Auto;
        if ((!sectionPbr && !sectionAutomatic) || section.IsTransparent || section.Alpha < 1.0f)
        {
            return false;
        }
        if (section.RuntimeHandle != 0 && (!section.AssetDepthWrite || section.AssetCull == MaterialCull::Front))
        {
            return false;
        }
    }
    const bool manualPbr = material.ShaderClassMode == MaterialMode::Manual && material.ShaderClass == ShaderClass::PBR;
    const bool automaticModel = staticModel && material.ShaderClassMode == MaterialMode::Auto;
    if ((!manualPbr && !automaticModel) || material.IsTransparent || material.Alpha < 1.0f)
    {
        return false;
    }
    if (automaticModel)
    {
        const auto* model =
            ModelManager::GetStaticModel(ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity).ModelId);
        if (!model)
        {
            return false;
        }
        for (uint32_t mesh = 0; mesh < model->GetMeshCount(); ++mesh)
        {
            const auto part = model->GetMeshData(mesh).AppliedMaterialPartId;
            if (part == float(ShaderClass::Transparent) || part == float(ShaderClass::Shadow))
            {
                return false;
            }
        }
    }
    if (ComponentManager::HasComponent<ShaderComponent>(entity))
    {
        const auto& shader = ComponentManager::GetComponentUnchecked<ShaderComponent>(entity);
        if ((!shader.VsPath.empty() && shader.VsPath != "shader/hlsl/build/modelshaderVS.cso") ||
            (!shader.PsPath.empty() && shader.PsPath != "shader/hlsl/build/modelshaderPS.cso"))
        {
            return false;
        }
    }
    return true;
}

bool GPUDrivenRenderer::GeometryReady(uint32_t meshID)
{
    return meshID < Data().CpuGeometry.size() && Data().CpuGeometry[meshID].Ready != 0;
}

bool GPUDrivenRenderer::HandlesEntity(uint32_t entity)
{
    if (!Data().Active)
    {
        return false;
    }
    const auto& ids = GpuScene::GetEntityInstances(entity);
    if (ids.empty())
    {
        return false;
    }
    for (auto id : ids)
    {
        const auto* instance = GpuScene::GetInstance(id);
        if (!instance || !(instance->Flags & OpaqueInstanceFlag))
        {
            return false;
        }
    }
    return true;
}

void GPUDrivenRenderer::Prepare(RenderGraph& graph, RenderGraph::ResourceHandle instances,
                                RenderGraph::ResourceHandle visibility, uint32_t slots, uint32_t capacity,
                                uint32_t meshes)
{
    auto& state = Data();
    for (auto& pending : state.Frames)
    {
        if (!pending.FeedbackFence || pending.FeedbackFence > GraphicsDevice::GetCompletedFence())
        {
            continue;
        }
        D3D12_RANGE range{0, 16};
        void* mapped = nullptr;
        if (SUCCEEDED(pending.Feedback->Map(0, &range, &mapped)))
        {
            const auto* counters = static_cast<const uint32_t*>(mapped);
            state.Overflow.VisibleInstanceOverflow += counters[1];
            state.Overflow.InvalidIndirectCommands += counters[2];
            if (counters[1] || counters[2])
            {
                state.Failed = true;
                WriteGraphicsLog("GPU Driven capacity/reference failure; regular mesh fallback retained\n");
            }
            if (pending.FeedbackFence > state.LatestFeedbackFence)
            {
                state.Overflow.VisibleInstances = counters[0];
                state.Overflow.HasSample = true;
                state.LatestFeedbackFence = pending.FeedbackFence;
            }
            D3D12_RANGE noWrite{0, 0};
            pending.Feedback->Unmap(0, &noWrite);
        }
        pending.FeedbackFence = 0;
    }
    state.Active = false;
    state.VisibilityResolvedThisFrame = false;
    state.Calls = 0;
    state.SubmissionMs = 0;
    const bool compatible = GetGeometryRenderingMode() != GeometryRenderingMode::Legacy &&
                            (state.Enabled || RendererSettings::IsGeometryDebugActive()) &&
                            !state.Failed && CompatibleMode();
    if (compatible != state.PreviousCompatible)
    {
        GPUVisibility::Invalidate("GPU/CPU path changed");
    }
    state.PreviousCompatible = compatible;
    if (!compatible)
    {
        VirtualGeometryTraversal::InvalidateHistory();
        return;
    }
    try
    {
        Initialize();
    }
    catch (const exception& error)
    {
        state.Failed = true;
        WriteGraphicsLog("GPU Driven CPU fallback: %s\n", error.what());
        return;
    }
    if (RendererSettings::GetComputeGBufferEnabled() &&
        (!state.VisibilityPSO || !state.VisibilityResolvePSO || !state.IndexedVelocityPSO))
    {
        return;
    }
    auto* device = GraphicsDevice::GetDevice();
    const uint32_t frameIndex = GraphicsDevice::GetFrameIndex();
    state.FrameIndex = frameIndex;
    auto& frame = Frame();
    state.Slots = slots;
    state.Meshes = meshes;
    // 疎なメッシュテーブルには、アリーナのジオメトリを持たないアニメーションレコードが含まれ得る。
    state.CpuGeometry.resize((max)(size_t(meshes), state.CpuGeometry.size()));
    auto prepare = [&](GpuSceneBuffer& buffer, uint32_t count, uint32_t stride, const wchar_t* name, bool uav = false) {
        buffer.BeginFrame(frameIndex);
        buffer.Ensure(device, count, stride, frameIndex, name, uav);
    };
    prepare(state.Vertices, static_cast<uint32_t>(state.CpuVertices.size()), sizeof(StaticModelVertex),
            L"Global Static Vertices");
    prepare(state.Indices, static_cast<uint32_t>(state.CpuIndices.size()), 4, L"Global Static Indices");
    prepare(state.Geometry, meshes, sizeof(GPUDrivenGeometryData), L"GPU Driven Mesh Geometry");
    prepare(frame.Visible, capacity, sizeof(Visibility::VisibleInstanceData), L"GPU Driven Visible LOD Instances",
            true);
    prepare(frame.Commands, capacity, sizeof(GPUIndirectDrawCommand), L"GPU Driven Commands", true);
    prepare(frame.Count, 4, 4, L"GPU Driven Count", true);
    if (!frame.Feedback)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(16);
        if (FAILED(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_COPY_DEST),
                                                   nullptr, IID_PPV_ARGS(&frame.Feedback))))
        {
            state.Failed = true;
            return;
        }
    }
    const uint64_t vertexBytes = state.Vertices.StageRanges(
        device, frameIndex, state.CpuVertices.data(), static_cast<uint32_t>(state.CpuVertices.size()),
        state.NewVertices.View());
    const uint64_t indexBytes = state.Indices.StageRanges(
        device, frameIndex, state.CpuIndices.data(), static_cast<uint32_t>(state.CpuIndices.size()),
        state.NewIndices.View());
    const uint64_t meshBytes =
        state.Geometry.Stage(device, frameIndex, state.CpuGeometry.data(), meshes, state.NewGeometry);
    state.LastGeometryUploadBytes = vertexBytes + indexBytes;
    const auto vertices =
        Import(graph, "Global Static Vertices", state.Vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    const auto indices = Import(graph, "Global Static Indices", state.Indices, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    const auto geometry =
        Import(graph, "GPU Driven Geometry", state.Geometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const auto visible =
        Import(graph, "Visible Instance List", frame.Visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    const auto count = Import(graph, "Indirect Command Count", frame.Count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    const auto arguments = Import(graph, "Indirect Commands", frame.Commands, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    if (vertexBytes || indexBytes || meshBytes)
    {
        graph.AddPass(
            "GPU Driven Geometry Update",
            [=](RenderGraph::PassBuilder& builder) {
                if (vertexBytes)
                {
                    builder.Write(vertices, D3D12_RESOURCE_STATE_COPY_DEST);
                }
                if (indexBytes)
                {
                    builder.Write(indices, D3D12_RESOURCE_STATE_COPY_DEST);
                }
                if (meshBytes)
                {
                    builder.Write(geometry, D3D12_RESOURCE_STATE_COPY_DEST);
                }
            },
            [frameIndex](ID3D12GraphicsCommandList* list) {
                auto& data = Data();
                data.Vertices.Copy(list, frameIndex);
                data.Indices.Copy(list, frameIndex);
                data.Geometry.Copy(list, frameIndex);
                // Keep pending changes if graph preparation or compilation fails before recording.
                data.NewVertices.Clear();
                data.NewIndices.Clear();
                data.NewGeometry.clear();
            });
    }
    graph.AddPass(
        "GPU Driven Counter Reset",
        [=](RenderGraph::PassBuilder& builder) {
            builder.Write(count, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        },
        [](ID3D12GraphicsCommandList* list) {
            auto& data = Data();
            list->SetComputeRootSignature(data.ResetRoot.Get());
            list->SetPipelineState(data.ResetPSO.Get());
            list->SetComputeRootUnorderedAccessView(0, Frame().Count.Resource()->GetGPUVirtualAddress());
            list->Dispatch(1, 1, 1);
        });
    RenderGraph::ResourceHandle selected;
    try
    {
        selected = GPUVisibility::Prepare(graph, instances, visibility, geometry, state.Geometry.Resource(), slots,
                                          capacity, meshes);
    }
    catch (const exception& error)
    {
        state.Failed = true;
        GPUVisibility::Invalidate("Visibility initialization failed");
        WriteGraphicsLog("GPU Visibility CPU fallback: %s\n", error.what());
        return;
    }
    auto bindCompute = [](ID3D12GraphicsCommandList* list, bool generate) {
        auto& data = Data();
        auto& buffers = Frame();
        list->SetComputeRootSignature(data.ComputeRoot.Get());
        list->SetPipelineState(generate ? data.GeneratePSO.Get() : data.CompactPSO.Get());
        list->SetComputeRootShaderResourceView(0, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(
            1, (generate ? buffers.Visible.Resource() : GPUVisibility::ResultBuffer())->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(2, data.Geometry.Resource()->GetGPUVirtualAddress());
        list->SetComputeRootShaderResourceView(3, buffers.Count.Resource()->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(
            4, (generate ? buffers.Commands.Resource() : buffers.Visible.Resource())->GetGPUVirtualAddress());
        list->SetComputeRootUnorderedAccessView(5, buffers.Count.Resource()->GetGPUVirtualAddress());
        const uint32_t limits[] = {data.Slots, buffers.Commands.Capacity(), data.Meshes};
        list->SetComputeRoot32BitConstants(6, 3, limits, 0);
    };
    graph.AddPass(
        "Compact Visible Instances",
        [=](RenderGraph::PassBuilder& builder) {
            builder.Read(instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .Read(selected, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .Read(geometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .Write(visible, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                .ReadWrite(count, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        },
        [bindCompute](ID3D12GraphicsCommandList* list) {
            RenderProfiler::ScopedEvent profile("Compact Visible Instances", list);
            bindCompute(list, false);
            if (Data().Slots)
            {
                list->Dispatch((Data().Slots + 63) / 64, 1, 1);
            }
        });
    // GPUDrivenCompactCS emits at most one record per slot, reserving only up to Commands.Capacity().
    const uint32_t maxPossibleCommands = (min)(slots, frame.Commands.Capacity());
    graph.AddPass(
        "Generate Indirect Commands",
        [=](RenderGraph::PassBuilder& builder) {
            builder.Read(instances, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .Read(geometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .Read(visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                .ReadWrite(count, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)
                .Write(arguments, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        },
        [bindCompute, maxPossibleCommands](ID3D12GraphicsCommandList* list) {
            RenderProfiler::ScopedEvent profile("Generate Indirect Commands", list);
            bindCompute(list, true);
            if (maxPossibleCommands > 0)
            {
                list->Dispatch((maxPossibleCommands + 63) / 64, 1, 1);
            }
        });
    graph.AddPass(
        "GPU Driven overflow feedback",
        [=](RenderGraph::PassBuilder& builder) {
            builder.Read(count, D3D12_RESOURCE_STATE_COPY_SOURCE);
        },
        [](ID3D12GraphicsCommandList* commands) {
            auto& target = Frame();
            commands->CopyBufferRegion(target.Feedback.Get(), 0, target.Count.Resource(), 0, 16);
            target.FeedbackFence = GraphicsDevice::GetPendingSubmissionFence();
        });
    if (!RendererSettings::GetComputeGBufferEnabled())
    {
        MeshShaderRenderer::Prepare(graph, instances, visible, count, arguments, frame.Visible.Resource(),
                                    frame.Count.Resource(), frame.Commands.Resource(), frame.Commands.Capacity(),
                                    maxPossibleCommands, meshes);
    }
    state.Active = true;
    for (const auto& [texture, users] : state.TextureUsers)
    {
        if (users)
        {
            TextureManager::TouchTexture(static_cast<int>(texture));
        }
    }
}

void GPUDrivenRenderer::Draw(ID3D12GraphicsCommandList* commands)
{
    auto& state = Data();
    if (!state.Active)
    {
        return;
    }
    if (state.CpuVertices.empty() || state.CpuIndices.empty())
    {
        return;
    }
    const auto start = chrono::steady_clock::now();
    if (MeshShaderRenderer::IsActive() && !RendererSettings::GetComputeGBufferEnabled())
    {
        const D3D12_VERTEX_BUFFER_VIEW vb{state.Vertices.Resource()->GetGPUVirtualAddress(),
                                          static_cast<UINT>(state.CpuVertices.size() * sizeof(StaticModelVertex)),
                                          sizeof(StaticModelVertex)};
        const D3D12_INDEX_BUFFER_VIEW ib{state.Indices.Resource()->GetGPUVirtualAddress(),
                                         static_cast<UINT>(state.CpuIndices.size() * 4), DXGI_FORMAT_R32_UINT};
        commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        commands->IASetVertexBuffers(0, 1, &vb);
        commands->IASetIndexBuffer(&ib);
        MeshShaderRenderer::Draw(commands, state.Vertices);
        state.Calls = 2;
        state.SubmissionMs = chrono::duration<double, milli>(chrono::steady_clock::now() - start).count();
        return;
    }
    RenderGraph graph;
    graph.SetName("GPU Driven 描画");
    graph.ReserveResources(DrawGraphResourceCapacity);
    RenderGraph::ImportedResource input{};
    input.HasFinalState = true;
    input.InitialState = input.FinalState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.Name = "Opaque Scene Instances";
    input.Resource = GpuScene::InstanceBuffer();
    const auto instances = graph.ImportResource(input);
    input.Name = "Opaque Scene Materials";
    input.Resource = GpuScene::MaterialBuffer();
    const auto materials = graph.ImportResource(input);
    const auto vertices =
        Import(graph, "Opaque Global Vertices", state.Vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    const auto indices = Import(graph, "Opaque Global Indices", state.Indices, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    const auto arguments =
        Import(graph, "Opaque Indirect Commands", Frame().Commands, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    const auto count = Import(graph, "Opaque Command Count", Frame().Count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    input.Name = "Opaque Visibility Debug";
    input.Resource = GPUVisibility::ResultBuffer();
    const auto selected = graph.ImportResource(input);
    // マテリアルごとの専用 PSO：コマンドをマテリアルの区画に振り分け、区画ごとに自分の PSO で 1 回だけ描く
    // mesh nodes：コマンド列も振り分けも使わず、可視リストを直接読んで描く（専用 PSO の区画は mesh node 配列
    // VGRaster[k] が受け持つ）。作成中・非対応・容量超過のときだけ、従来の区画の振り分け + ExecuteIndirect で描く
    VirtualGeometryMeshNodes::BeginGpuDrivenFrame();
    const bool computeGBuffer = RendererSettings::GetComputeGBufferEnabled();
    {
        // 専用 PS の区画を組み込む設定のときだけ、専用 PSO のマテリアルを集める（集めると専用 PSO のコンパイルが走る）
        std::vector<MaterialGraphSpecialization::NativeMaterial> specializedMaterials;
        if (!computeGBuffer && VirtualGeometryMeshNodes::GetSettings().Enabled &&
            VirtualGeometryMeshNodes::GetSettings().Specialization)
        {
            specializedMaterials =
                MaterialGraphSpecialization::BuildGpuDrivenMaterials(VirtualGeometryMeshNodes::MaxSlots - 1);
        }
        VirtualGeometryMeshNodes::UpdateGpuDrivenMaterials(specializedMaterials);
    }
    const auto opaqueVariant = computeGBuffer ? VirtualGeometryMeshNodes::Variant::GpuDrivenVisibility
                                              : VirtualGeometryMeshNodes::Variant::GpuDrivenOpaque;
    const bool useNodes = Frame().Commands.Capacity() <= VirtualGeometryMeshNodes::MaxClusters &&
                          VirtualGeometryMeshNodes::Ready(opaqueVariant);
    MaterialGraphSpecialization::DrawPlan plan;
    if (!computeGBuffer && !useNodes)
    {
        plan = MaterialGraphSpecialization::BuildDrawPlan(MaterialGraphSpecialization::Pipeline::GpuDriven, 3u);
    }
    RenderGraph::ResourceHandle nodeVisible, nodeGeometry;
    if (useNodes)
    {
        nodeVisible =
            Import(graph, "Opaque Node Visible List", Frame().Visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        nodeGeometry =
            Import(graph, "Opaque Node Geometry", state.Geometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    // Setup only needs the resource state; the stored draw callback owns the PSO plan.
    const auto commandState = plan.Active() || useNodes ? D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                                        : D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    graph.AddPass(
        "Opaque GPU Driven",
        [=](RenderGraph::PassBuilder& builder) {
            const auto sceneRead =
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            builder.Read(instances, sceneRead)
                .Read(materials, sceneRead)
                .Read(selected, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                .Read(vertices, useNodes ? D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                               D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                         : D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER)
                .Read(indices, useNodes ? D3D12_RESOURCE_STATE_INDEX_BUFFER |
                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                                        : D3D12_RESOURCE_STATE_INDEX_BUFFER)
                .Read(arguments, commandState)
                .Read(count, commandState);
            if (useNodes)
            {
                builder.Read(nodeVisible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(nodeGeometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
        },
        [plan = std::move(plan), useNodes, opaqueVariant](ID3D12GraphicsCommandList* list) {
            auto& data = Data();
            RenderProfiler::ScopedEvent profile("Opaque ExecuteIndirect", list);
            // 振り分け（コンピュート）。失敗したら従来どおり 1 本の列を元の PSO で描く……が、
            // その場合は列が INDIRECT_ARGUMENT でないので、状態を戻してから描く
            MaterialGraphSpecialization::PartitionOutput partition;
            const uint32_t capacity = Frame().Commands.Capacity();
            bool specialized = false;
            if (plan.Active() && !RendererSettings::GetComputeGBufferEnabled())
            {
                RenderProfiler::ScopedEvent partitionProfile("Material Partition", list);
                specialized = MaterialGraphSpecialization::PartitionCommands(
                    list, plan, Frame().Commands.Resource(), Frame().Count.Resource(), 0, capacity, partition);
            }
            if (plan.Active() && !specialized)
            {
                const D3D12_RESOURCE_BARRIER barriers[] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)};
                list->ResourceBarrier(2, barriers);
            }
            ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
            list->SetDescriptorHeaps(1, &heap);
            list->SetGraphicsRootSignature(data.OpaqueRoot.Get());
            NoiseCacheBindings::BindGraphics(list, NoiseCacheBindings::GpuDrivenRoot);
            list->SetPipelineState(RendererSettings::GetComputeGBufferEnabled() ? data.VisibilityPSO.Get()
                                   : specialized                                ? plan.Generic
                                                                                : data.OpaquePSO.Get());
            ConstantBuffer3D constants{};
            XMMATRIX view, projection;
            Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
            constants.View = XMMatrixTranspose(view);
            constants.Projection = XMMatrixTranspose(projection);
            // mesh nodes の微小三角形カリング（画素の中心を覆わない三角形を捨てる）が使う描画先の大きさ
            constants.ViewportSize = {static_cast<float>(GraphicsDevice::GetSceneWidth()),
                                      static_cast<float>(GraphicsDevice::GetSceneHeight())};
            const auto cameraEntity = Camera::GetCameraEntity();
            if (ComponentManager::HasComponent<TransformComponent>(cameraEntity))
            {
                constants.CameraPos =
                    ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity).Position;
            }
            list->SetGraphicsRootDescriptorTable(1, FrameConstants::AllocateTransientConstantBuffer(constants));
            list->SetGraphicsRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
            list->SetGraphicsRootShaderResourceView(3, GpuScene::MaterialBuffer()->GetGPUVirtualAddress());
            list->SetGraphicsRootShaderResourceView(6, GPUVisibility::ResultBuffer()->GetGPUVirtualAddress());
            const CD3DX12_GPU_DESCRIPTOR_HANDLE textures(heap->GetGPUDescriptorHandleForHeapStart(),
                                                         FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                                         FrameConstants::GetCbvIncrementSize());
            list->SetGraphicsRootDescriptorTable(4, textures);
            const uint32_t textureLimits[] = {FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                              static_cast<uint32_t>(TextureManager::GetDefaultTextureIndex()) -
                                                  FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                              GPUVisibility::ShadingDebugMode()};
            list->SetGraphicsRoot32BitConstants(5, 3, textureLimits, 0);
            {
                uint32_t detail[TerrainDetailSettings::kConstantCount];
                TerrainDetailSettings::Get().Pack(detail, RenderConfiguration::GetResolutionScale());
                list->SetGraphicsRoot32BitConstants(5, TerrainDetailSettings::kConstantCount, detail, 4);
            }
            list->SetGraphicsRootConstantBufferView(12, LightingResources::GetCurrentLightConstantBufferAddress());
            const D3D12_VERTEX_BUFFER_VIEW vb{data.Vertices.Resource()->GetGPUVirtualAddress(),
                                              static_cast<UINT>(data.CpuVertices.size() * sizeof(StaticModelVertex)),
                                              sizeof(StaticModelVertex)};
            const D3D12_INDEX_BUFFER_VIEW ib{data.Indices.Resource()->GetGPUVirtualAddress(),
                                             static_cast<UINT>(data.CpuIndices.size() * 4), DXGI_FORMAT_R32_UINT};
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            list->IASetVertexBuffers(0, 1, &vb);
            list->IASetIndexBuffer(&ib);
            if (useNodes)
            {
                list->SetGraphicsRootShaderResourceView(16, Frame().Visible.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(17, Frame().Count.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(18, data.Geometry.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(19, data.Vertices.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(20, data.Indices.Resource()->GetGPUVirtualAddress());
                if (VirtualGeometryMeshNodes::DispatchPipline(list, opaqueVariant, capacity))
                {
                    ++data.Calls;
                    return;
                }
                // 記録できなかった：従来の ExecuteIndirect で描く（コマンド列を INDIRECT_ARGUMENT にして戻す）
                const D3D12_RESOURCE_BARRIER toIndirect[] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)};
                list->ResourceBarrier(2, toIndirect);
                list->SetPipelineState(RendererSettings::GetComputeGBufferEnabled() ? data.VisibilityPSO.Get()
                                                                                    : data.OpaquePSO.Get());
                list->ExecuteIndirect(data.Signature.Get(), capacity, Frame().Commands.Resource(), 0,
                                      Frame().Count.Resource(), 0);
                ++data.Calls;
                const D3D12_RESOURCE_BARRIER back[] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
                list->ResourceBarrier(2, back);
                return;
            }
            if (!specialized)
            {
                list->ExecuteIndirect(data.Signature.Get(), capacity, Frame().Commands.Resource(), 0,
                                      Frame().Count.Resource(), 0);
                ++data.Calls;
                if (plan.Active())
                {
                    // 描画パスの終わりの状態（宣言は NON_PIXEL_SHADER_RESOURCE）に戻す
                    const D3D12_RESOURCE_BARRIER barriers[] = {
                        CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                        CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                             D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
                    list->ResourceBarrier(2, barriers);
                }
                return;
            }
            // 区画 0（汎用）→ 区画 1..（専用）。それぞれ自分の区画だけを描く
            for (uint32_t segment = 0; segment < plan.Segments(); ++segment)
            {
                list->SetPipelineState(segment == 0 ? plan.Generic : plan.Passes[segment - 1]);
                list->ExecuteIndirect(data.Signature.Get(), capacity, partition.Items,
                                      uint64_t(segment) * capacity * sizeof(GPUIndirectDrawCommand), partition.Counters,
                                      MaterialGraphSpecialization::PartitionCounts + segment * 4);
                ++data.Calls;
            }
        },
        DrawGraphResourceCapacity);
    if (!graph.Compile() || !graph.Execute(commands))
    {
        throw runtime_error(graph.GetLastError());
    }
    state.SubmissionMs = chrono::duration<double, milli>(chrono::steady_clock::now() - start).count();
}

void GPUDrivenRenderer::BuildHiZ(ID3D12GraphicsCommandList* commands)
{
    auto& state = Data();
    // The scene-depth pass already includes the displaced chunk occluders.
    if (OcclusionCulling::GetPhase() == 2u && !VirtualGeometryTraversal::TwoPassActive())
    {
        return;
    }
    if (!state.Active || !GPUVisibility::GetSettings().Occlusion || !OcclusionCulling::IsAvailable())
    {
        OcclusionCulling::InvalidateHistory();
        return;
    }
    RenderGraph graph;
    graph.SetName("オクルーダー深度");
    graph.ReserveResources(DrawGraphResourceCapacity);
    const auto vertices =
        Import(graph, "Occluder Vertices", state.Vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
    const auto indices = Import(graph, "Occluder Indices", state.Indices, D3D12_RESOURCE_STATE_INDEX_BUFFER);
    const auto arguments = Import(graph, "Occluder Commands", Frame().Commands, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    const auto count = Import(graph, "Occluder Count", Frame().Count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
    RenderGraph::ImportedResource input{};
    input.Name = "Opaque Occluder Depth";
    input.Resource = OcclusionCulling::GetOccluderDepth();
    input.InitialState = input.FinalState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    input.HasFinalState = true;
    const auto depth = graph.ImportResource(input);
    input.Name = "Occluder Instances";
    input.Resource = GpuScene::InstanceBuffer();
    const auto instances = graph.ImportResource(input);
    input.Name = "Occluder Materials";
    input.Resource = GpuScene::MaterialBuffer();
    const auto materials = graph.ImportResource(input);
    // mesh nodes：コマンド列を使わず可視リストを直接読んで遮蔽物を描く（使えないときは従来の ExecuteIndirect）
    VirtualGeometryMeshNodes::BeginGpuDrivenFrame();
    const bool useNodes = Frame().Commands.Capacity() <= VirtualGeometryMeshNodes::MaxClusters &&
                          VirtualGeometryMeshNodes::Ready(VirtualGeometryMeshNodes::Variant::GpuDrivenOccluder);
    RenderGraph::ResourceHandle nodeVisible, nodeGeometry;
    if (useNodes)
    {
        nodeVisible =
            Import(graph, "Occluder Node Visible List", Frame().Visible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        nodeGeometry =
            Import(graph, "Occluder Node Geometry", state.Geometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    graph.AddPass(
        "Opaque Occluder Depth",
        [=](RenderGraph::PassBuilder& builder) {
            if (useNodes)
            {
                builder.Read(vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                           D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(indices, D3D12_RESOURCE_STATE_INDEX_BUFFER | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(arguments, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(nodeVisible, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
                    .Read(nodeGeometry, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            else
            {
                builder.Read(vertices, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER)
                    .Read(indices, D3D12_RESOURCE_STATE_INDEX_BUFFER)
                    .Read(arguments, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)
                    .Read(count, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
            }
            builder
                .Read(instances,
                      D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                .Read(materials, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                .Write(depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        },
        [useNodes](ID3D12GraphicsCommandList* list) {
            RenderProfiler::ScopedEvent profile("Opaque Occluder Depth", list);
            auto& data = Data();
            const auto dsv = OcclusionCulling::GetOccluderDsv();
            list->ClearDepthStencilView(dsv, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
            list->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
            const D3D12_VIEWPORT viewport{
                0, 0, float(OcclusionCulling::GetWidth()), float(OcclusionCulling::GetHeight()), 0, 1};
            const D3D12_RECT scissor{0, 0, LONG(OcclusionCulling::GetWidth()), LONG(OcclusionCulling::GetHeight())};
            list->RSSetViewports(1, &viewport);
            list->RSSetScissorRects(1, &scissor);
            ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
            list->SetDescriptorHeaps(1, &heap);
            list->SetGraphicsRootSignature(data.OpaqueRoot.Get());
            NoiseCacheBindings::BindGraphics(list, NoiseCacheBindings::GpuDrivenRoot);
            list->SetPipelineState(data.OccluderPSO.Get());
            XMMATRIX view, projection;
            Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
            ConstantBuffer3D constants{};
            constants.View = XMMatrixTranspose(view);
            constants.Projection = XMMatrixTranspose(projection);
            constants.ViewportSize = {static_cast<float>(GraphicsDevice::GetSceneWidth()),
                                      static_cast<float>(GraphicsDevice::GetSceneHeight())};
            list->SetGraphicsRootDescriptorTable(1, FrameConstants::AllocateTransientConstantBuffer(constants));
            list->SetGraphicsRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
            list->SetGraphicsRootShaderResourceView(3, GpuScene::MaterialBuffer()->GetGPUVirtualAddress());
            const D3D12_VERTEX_BUFFER_VIEW vb{data.Vertices.Resource()->GetGPUVirtualAddress(),
                                              uint32_t(data.CpuVertices.size() * sizeof(StaticModelVertex)),
                                              sizeof(StaticModelVertex)};
            const D3D12_INDEX_BUFFER_VIEW ib{data.Indices.Resource()->GetGPUVirtualAddress(),
                                             uint32_t(data.CpuIndices.size() * sizeof(uint32_t)), DXGI_FORMAT_R32_UINT};
            list->IASetVertexBuffers(0, 1, &vb);
            list->IASetIndexBuffer(&ib);
            list->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            if (useNodes)
            {
                list->SetGraphicsRootShaderResourceView(16, Frame().Visible.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(17, Frame().Count.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(18, data.Geometry.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(19, data.Vertices.Resource()->GetGPUVirtualAddress());
                list->SetGraphicsRootShaderResourceView(20, data.Indices.Resource()->GetGPUVirtualAddress());
                if (VirtualGeometryMeshNodes::DispatchPipline(
                        list, VirtualGeometryMeshNodes::Variant::GpuDrivenOccluder, Frame().Commands.Capacity()))
                {
                    list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                    return;
                }
                // 記録できなかった：従来の ExecuteIndirect（コマンド列を INDIRECT_ARGUMENT にして戻す）
                const D3D12_RESOURCE_BARRIER toIndirect[] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT),
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)};
                list->ResourceBarrier(2, toIndirect);
                list->SetPipelineState(data.OccluderPSO.Get());
                list->ExecuteIndirect(data.Signature.Get(), Frame().Commands.Capacity(), Frame().Commands.Resource(), 0,
                                      Frame().Count.Resource(), 0);
                const D3D12_RESOURCE_BARRIER back[] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Commands.Resource(),
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                    CD3DX12_RESOURCE_BARRIER::Transition(Frame().Count.Resource(),
                                                         D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)};
                list->ResourceBarrier(2, back);
                list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
                return;
            }
            list->ExecuteIndirect(data.Signature.Get(), Frame().Commands.Capacity(), Frame().Commands.Resource(), 0,
                                  Frame().Count.Resource(), 0);
            list->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        },
        DrawGraphResourceCapacity);
    if (!graph.Compile() || !graph.Execute(commands))
    {
        throw runtime_error(graph.GetLastError());
    }
    OcclusionCulling::BuildTemporal(commands, OcclusionCulling::GetOccluderDepth(), OcclusionCulling::GetOccluderSrv());
}

void GPUDrivenRenderer::DrawSecondPass(ID3D12GraphicsCommandList* commands)
{
    if (Data().Active && MeshShaderRenderer::IsActive() && !RendererSettings::GetComputeGBufferEnabled())
    {
        MeshShaderRenderer::DrawSecondPass(commands, Data().Vertices);
    }
}

void GPUDrivenRenderer::DrawVelocity(ID3D12GraphicsCommandList* commands)
{
    auto& state = Data();
    if (!state.Active || !commands)
    {
        return;
    }
    // 移動・頂点変形・変位スクロールのいずれも無いフレームは、全画面 Velocity パスと同一のため描画を省く。
    if (RenderCulling::GetSettings().StaticVelocitySkip && !GpuScene::HasDynamicVelocity())
    {
        return;
    }
    const D3D12_VERTEX_BUFFER_VIEW vb{state.Vertices.Resource()->GetGPUVirtualAddress(),
                                      static_cast<UINT>(state.CpuVertices.size() * sizeof(StaticModelVertex)),
                                      sizeof(StaticModelVertex)};
    const D3D12_INDEX_BUFFER_VIEW ib{state.Indices.Resource()->GetGPUVirtualAddress(),
                                     static_cast<UINT>(state.CpuIndices.size() * 4), DXGI_FORMAT_R32_UINT};
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    commands->IASetVertexBuffers(0, 1, &vb);
    commands->IASetIndexBuffer(&ib);
    if (MeshShaderRenderer::IsActive() && !RendererSettings::GetComputeGBufferEnabled())
    {
        MeshShaderRenderer::DrawVelocity(commands, state.Vertices);
        return;
    }
    if (!state.IndexedVelocityPSO)
    {
        return;
    }
    ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
    commands->SetDescriptorHeaps(1, &heap);
    commands->SetGraphicsRootSignature(state.OpaqueRoot.Get());
    NoiseCacheBindings::BindGraphics(commands, NoiseCacheBindings::GpuDrivenRoot);
    commands->SetPipelineState(state.IndexedVelocityPSO.Get());
    ConstantBuffer3D constants{};
    XMMATRIX view, projection;
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
    constants.View = XMMatrixTranspose(view);
    constants.Projection = XMMatrixTranspose(projection);
    constants.ViewportSize = {static_cast<float>(GraphicsDevice::GetSceneWidth()),
                              static_cast<float>(GraphicsDevice::GetSceneHeight())};
    constants.PreviousViewProjection =
        XMMatrixTranspose(XMLoadFloat4x4(&GraphicsDevice::GetPreviousViewMatrix()) *
                          XMLoadFloat4x4(&GraphicsDevice::GetPreviousProjectionMatrix()));
    commands->SetGraphicsRootDescriptorTable(1, FrameConstants::AllocateTransientConstantBuffer(constants));
    commands->SetGraphicsRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
    // mesh nodes：コマンド列を使わず可視リストを直接読む。SRV として読む間だけバッファを遷移させる
    VirtualGeometryMeshNodes::BeginGpuDrivenFrame();
    const auto nodeVariant = VirtualGeometryMeshNodes::Variant::GpuDrivenVelocity;
    if (Frame().Commands.Capacity() <= VirtualGeometryMeshNodes::MaxClusters &&
        VirtualGeometryMeshNodes::Ready(nodeVariant))
    {
        constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        struct Item
        {
            GpuSceneBuffer* Buffer;
            D3D12_RESOURCE_STATES Before;
        };
        // 読み取り専用のバッファは、現在の状態に NON_PIXEL_SHADER_RESOURCE を足す（コピー元・頂点・インデックスなど）
        Item items[] = {{&Frame().Visible, Frame().Visible.State},
                        {&Frame().Count, Frame().Count.State},
                        {&state.Geometry, state.Geometry.State},
                        {&state.Vertices, state.Vertices.State},
                        {&state.Indices, state.Indices.State}};
        std::vector<D3D12_RESOURCE_BARRIER> toRead, toOriginal;
        for (const auto& item : items)
        {
            if ((item.Before & read) == 0)
            {
                toRead.push_back(CD3DX12_RESOURCE_BARRIER::Transition(item.Buffer->Resource(), item.Before, read));
                toOriginal.push_back(CD3DX12_RESOURCE_BARRIER::Transition(item.Buffer->Resource(), read, item.Before));
            }
        }
        if (!toRead.empty())
        {
            commands->ResourceBarrier(static_cast<UINT>(toRead.size()), toRead.data());
        }
        commands->SetGraphicsRootShaderResourceView(16, Frame().Visible.Resource()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(17, Frame().Count.Resource()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(18, state.Geometry.Resource()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(19, state.Vertices.Resource()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(20, state.Indices.Resource()->GetGPUVirtualAddress());
        const bool dispatched =
            VirtualGeometryMeshNodes::DispatchPipline(commands, nodeVariant, Frame().Commands.Capacity());
        if (!toOriginal.empty())
        {
            commands->ResourceBarrier(static_cast<UINT>(toOriginal.size()), toOriginal.data());
        }
        if (dispatched)
        {
            return;
        }
        commands->SetPipelineState(state.IndexedVelocityPSO.Get());
    }
    commands->ExecuteIndirect(state.Signature.Get(), Frame().Commands.Capacity(), Frame().Commands.Resource(), 0,
                              Frame().Count.Resource(), 0);
}

bool GPUDrivenRenderer::IsEnabled()
{
    return Data().Enabled;
}

bool GPUDrivenRenderer::GetDebugReadback()
{
    return Data().DebugReadback;
}

void GPUDrivenRenderer::SetDebugReadback(bool enabled)
{
    Data().DebugReadback = enabled;
}

const GPUDrivenRenderer::OverflowStatistics& GPUDrivenRenderer::GetOverflowStatistics()
{
    return Data().Overflow;
}

bool GPUDrivenRenderer::IsActive()
{
    return Data().Active;
}

void GPUDrivenRenderer::SetEnabled(bool enabled)
{
    Data().Enabled = enabled;
}

void GPUDrivenRenderer::Shutdown()
{
    // Full device teardown only. Finish before the shared PSO cache and DXC
    // settings are released. Scene changes and resizes never wait here.
    auto& pending = Data().PendingDisplayDetail;
    if (pending.valid())
    {
        pending.wait();
    }
    MeshShaderRenderer::Shutdown();
    GPUVisibility::Shutdown();
    Data() = {};
}

ID3D12Resource* GPUDrivenRenderer::CommandBuffer()
{
    return Frame().Commands.Resource();
}

ID3D12Resource* GPUDrivenRenderer::CountBuffer()
{
    return Frame().Count.Resource();
}

ID3D12Resource* GPUDrivenRenderer::VisibleBuffer()
{
    return Frame().Visible.Resource();
}

ID3D12Resource* GPUDrivenRenderer::GeometryBuffer()
{
    return Data().Geometry.Resource();
}

uint32_t GPUDrivenRenderer::CommandCapacity()
{
    return Frame().Commands.Capacity();
}

double GPUDrivenRenderer::SubmissionMilliseconds()
{
    return Data().SubmissionMs;
}

uint32_t GPUDrivenRenderer::ExecuteCalls()
{
    return Data().Calls;
}

void GPUDrivenRenderer::RecordOpaqueSubmission(double milliseconds)
{
    (Data().Active ? Data().GpuOpaqueMs : Data().CpuOpaqueMs) = milliseconds;
}

void GPUDrivenRenderer::TrackEntityTextures(uint32_t entity, const vector<uint32_t>& descriptors)
{
    auto& state = Data();
    if (auto found = state.EntityTextures.find(entity); found != state.EntityTextures.end())
    {
        if (found->second == descriptors)
        {
            return;
        }
        for (uint32_t descriptor : found->second)
        {
            auto user = state.TextureUsers.find(descriptor);
            if (user != state.TextureUsers.end() && --user->second == 0)
            {
                state.TextureUsers.erase(user);
            }
        }
        state.EntityTextures.erase(found);
    }
    if (descriptors.empty())
    {
        return;
    }
    state.EntityTextures[entity] = descriptors;
    for (uint32_t descriptor : descriptors)
    {
        ++state.TextureUsers[descriptor];
    }
}

void GPUDrivenRenderer::DrawDebug()
{
    auto& state = Data();
    ImGui::Checkbox("Enabled", &state.Enabled);
    int geometryPath = 0;
    if (state.Enabled)
    {
        geometryPath = 1;
        if (MeshShaderRenderer::GetSettings().Enabled)
        {
            geometryPath = 2;
        }
    }
    const char* paths[] = {"Traditional", "GPU Driven Traditional", "GPU Driven Mesh Shader"};
    if (ImGui::Combo("Rendering Geometry Path", &geometryPath, paths, 3))
    {
        state.Enabled = geometryPath != 0;
        MeshShaderRenderer::GetSettings().Enabled = geometryPath == 2;
        GPUVisibility::Invalidate("Geometry path changed");
    }
    ImGui::Text("Opaque path: %s", state.Active ? "GPU Driven" : "CPU fallback");
    if (state.Enabled && !CompatibleMode())
    {
        ImGui::TextUnformatted("Requires Deferred mode.");
    }
    if (state.Failed)
    {
        ImGui::TextUnformatted("Pipeline initialization failed; see Data/Logs/init_log.txt");
    }
    ImGui::Text("ExecuteIndirect calls: %u", state.Calls);
    ImGui::Text("Max command capacity: %u", Frame().Commands.Capacity());
    ImGui::Text("Indirect buffer memory: %.2f KiB",
                double(Frame().Commands.MemoryBytes() + Frame().Count.MemoryBytes()) / 1024);
    ImGui::Text("GPU submission CPU: %.4f ms", state.SubmissionMs);
    ImGui::Text("Opaque CPU submission comparison: CPU %.4f / GPU %.4f ms", state.CpuOpaqueMs, state.GpuOpaqueMs);
    uint64_t memory = 0;
    for (const auto& buffers : state.Frames)
    {
        memory += buffers.Commands.MemoryBytes() + buffers.Count.MemoryBytes() + buffers.Visible.MemoryBytes();
    }
    ImGui::Text("All frame command/count/visible memory: %.2f KiB", double(memory) / 1024);
    ImGui::Text("Global geometry memory: %.2f MiB",
                double(state.Vertices.MemoryBytes() + state.Indices.MemoryBytes() + state.Geometry.MemoryBytes()) /
                    (1024 * 1024));
    for (const auto& pass : RenderProfiler::GetLatest().Passes)
    {
        if (pass.Name == "GPU Scene Culling" || pass.Name == "Generate Indirect Commands" ||
            pass.Name == "Opaque ExecuteIndirect" || pass.Name == "GBuffer / Opaque")
        {
            ImGui::Text("%s: GPU %.4f ms / CPU %.4f ms", pass.Name.c_str(), pass.GpuMs, pass.CpuMs);
        }
    }
    ImGui::Checkbox("Debug command readback (stalls GPU)", &state.DebugReadback);
    if (state.DebugReadback)
    {
        ImGui::Text("Debug sample visible/generated/executed commands: %u", state.DebugCount);
        for (const auto& command : state.DebugCommands)
        {
            const auto* instance = GpuScene::GetInstance(command.InstanceID);
            ImGui::Text("Instance %u, mesh %u: indices %u, start %u, base %d", command.InstanceID,
                        instance ? instance->MeshIndex : UINT32_MAX, command.Draw.IndexCountPerInstance,
                        command.Draw.StartIndexLocation, command.Draw.BaseVertexLocation);
        }
    }
    else
    {
        ImGui::TextUnformatted("Counts remain on GPU; enable debug readback to inspect.");
    }
}

void GPUDrivenRenderer::EndFrame()
{
    MeshShaderRenderer::EndFrame();
    auto& state = Data();
    if (state.DebugReadback && state.Active)
    {
        vector<uint8_t> bytes;
        if (RenderCapture::ReadBuffer(CountBuffer(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, 4, bytes))
        {
            memcpy(&state.DebugCount, bytes.data(), 4);
            const uint32_t samples = (min)(state.DebugCount, 16u);
            if (samples && RenderCapture::ReadBuffer(CommandBuffer(), D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                                                     uint64_t(samples) * sizeof(GPUIndirectDrawCommand), bytes))
            {
                state.DebugCommands.resize(samples);
                memcpy(state.DebugCommands.data(), bytes.data(), bytes.size());
            }
            else
            {
                state.DebugCommands.clear();
            }
        }
    }
}

namespace
{
    // GPU 駆動のマテリアル評価（DeferredPS を含むコンピュート）に共通のルート引数を設定する。
    // 頂点・インデックスは呼び出し側で NON_PIXEL_SHADER_RESOURCE にしておく（ScopedGeometryRead）。
    void BindMaterialEvaluationRoot(ID3D12GraphicsCommandList* commands, State& data, ID3D12PipelineState* pipeline,
                                    D3D12_GPU_DESCRIPTOR_HANDLE constants)
    {
        ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
        commands->SetDescriptorHeaps(1, &heap);
        commands->SetComputeRootSignature(data.OpaqueRoot.Get());
        NoiseCacheBindings::BindCompute(commands, NoiseCacheBindings::GpuDrivenRoot);
        commands->SetPipelineState(pipeline);
        commands->SetComputeRootDescriptorTable(1, constants);
        commands->SetComputeRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
        commands->SetComputeRootShaderResourceView(3, GpuScene::MaterialBuffer()->GetGPUVirtualAddress());
        commands->SetComputeRootShaderResourceView(6, GPUVisibility::ResultBuffer()->GetGPUVirtualAddress());
        commands->SetComputeRootShaderResourceView(7, data.Vertices.Resource()->GetGPUVirtualAddress());
        commands->SetComputeRootShaderResourceView(8, data.Indices.Resource()->GetGPUVirtualAddress());
        commands->SetComputeRootShaderResourceView(9, data.Geometry.Resource()->GetGPUVirtualAddress());
        commands->SetComputeRootDescriptorTable(4,
                                                CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(),
                                                                              FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                                                              FrameConstants::GetCbvIncrementSize()));
        static const bool rate = ReadEnvironmentFlagOnce("DX12_MATERIAL_SHADING_RATE");
        const UINT limits[] = {FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                               static_cast<UINT>(TextureManager::GetDefaultTextureIndex()) -
                                   FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                               GPUVisibility::ShadingDebugMode(), rate ? 1u : 0u};
        commands->SetComputeRoot32BitConstants(5, 4, limits, 0);
        uint32_t detail[TerrainDetailSettings::kConstantCount];
        TerrainDetailSettings::Get().Pack(detail, RenderConfiguration::GetResolutionScale());
        commands->SetComputeRoot32BitConstants(5, TerrainDetailSettings::kConstantCount, detail, 4);
        commands->SetComputeRootConstantBufferView(12, LightingResources::GetCurrentLightConstantBufferAddress());
    }

    // 頂点・インデックスを一時的にコンピュートから読める状態にする（スコープの終わりで元へ戻す）。
    class ScopedGeometryRead
    {
      public:
        ScopedGeometryRead(ID3D12GraphicsCommandList* commands, State& data)
            : m_Commands(commands), m_Data(data), m_VertexState(data.Vertices.State), m_IndexState(data.Indices.State)
        {
            Transition(m_Data.Vertices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            Transition(m_Data.Indices, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
        ~ScopedGeometryRead()
        {
            Transition(m_Data.Vertices, m_VertexState);
            Transition(m_Data.Indices, m_IndexState);
        }
        ScopedGeometryRead(const ScopedGeometryRead&) = delete;
        ScopedGeometryRead& operator=(const ScopedGeometryRead&) = delete;

      private:
        void Transition(GpuSceneBuffer& buffer, D3D12_RESOURCE_STATES after)
        {
            if (buffer.State != after)
            {
                const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(buffer.Resource(), buffer.State, after);
                m_Commands->ResourceBarrier(1, &barrier);
                buffer.State = after;
            }
        }

        ID3D12GraphicsCommandList* m_Commands;
        State& m_Data;
        D3D12_RESOURCE_STATES m_VertexState, m_IndexState;
    };
}

bool GPUDrivenRenderer::ResolveVisibility(ID3D12GraphicsCommandList* commands, D3D12_GPU_DESCRIPTOR_HANDLE visibility,
                                          D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, UINT width, UINT height)
{
    auto& data = Data();
    if (!commands || !data.Active || !data.VisibilityResolvePSO || !width || !height)
    {
        return false;
    }
    ScopedGeometryRead geometryRead(commands, data);
    ConstantBuffer3D constants{};
    XMMATRIX view, projection;
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
    constants.View = XMMatrixTranspose(view);
    constants.Projection = XMMatrixTranspose(projection);
    const auto entity = Camera::GetCameraEntity();
    if (ComponentManager::HasComponent<TransformComponent>(entity))
    {
        constants.CameraPos = ComponentManager::GetComponentUnchecked<TransformComponent>(entity).Position;
    }
    data.LastResolveConstants = constants;
    data.VisibilityResolvedThisFrame = true;
    BindMaterialEvaluationRoot(commands, data, data.VisibilityResolvePSO.Get(),
                               FrameConstants::AllocateTransientConstantBuffer(constants));
    ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
    commands->SetComputeRootDescriptorTable(10, visibility);
    commands->SetComputeRootDescriptorTable(13, depthSrv);
    commands->SetComputeRootDescriptorTable(11,
                                            CD3DX12_GPU_DESCRIPTOR_HANDLE(heap->GetGPUDescriptorHandleForHeapStart(),
                                                                          RendererState::g_kGBUFFER_UAV_START_INDEX,
                                                                          FrameConstants::GetCbvIncrementSize()));
    commands->Dispatch((width + 15) / 16, (height + 15) / 16, 1);
    return true;
}

namespace
{
    // GPUDrivenDisplayDetailCS.hlsl の定数（common.hlsl の SHADER_DISPLAY_MATERIAL_DETAIL と同じ並び）
    struct DisplayDetailConstants
    {
        ConstantBuffer3D Base;
        XMFLOAT4 Params; // xy = ジッター（正規化 UV）, z = 強さ, w = 露出
        // x = TSR 入力の SRV のヒープ番号、最上位ビットは時間で動くグラフの使用中フラグ
        // y・z = 専用版が受け持つマテリアル（GPU マテリアル番号 + 1 を 16 ビットずつ、最大 4 つ。0 = 空き）
        // w = この dispatch が受け持つマテリアル + 1（0 = 汎用版：y・z 以外のすべて）
        XMUINT4 Indices;
    };
    // 専用版で評価するマテリアルの上限（Indices.y・z に入る数）。超えた分は汎用版が受け持つ
    constexpr size_t kMaxSpecializedDisplayDetailMaterials = 4;
    constexpr uint32_t kMaxPackedDisplayDetailMaterial = 0xfffeu;
    constexpr uint32_t kAnimatedGraphInUseBit = 0x80000000u;
    static_assert(sizeof(DisplayDetailConstants) <= RendererState::g_kCB_ALIGNED_SIZE,
                  "Display detail constants must fit one transient constant buffer slot");
    static_assert(offsetof(DisplayDetailConstants, Params) == sizeof(ConstantBuffer3D),
                  "Display detail values must follow ConstantBuffer3D directly");

    constexpr const wchar_t* kDisplayDetailComputeShader = L"shader/hlsl/GPUDrivenDisplayDetailCS.hlsl";
    constexpr const wchar_t* kDisplayDetailMaskShader = L"shader/hlsl/GPUDrivenDisplayDetailMask.hlsl";

    bool CompileDisplayDetailShader(const wchar_t* file, const char* entry, const char* target,
                                    const D3D_SHADER_MACRO* defines, ComPtr<ID3DBlob>& code)
    {
        ComPtr<ID3DBlob> errors;
        const HRESULT hr =
            D3DCompileFromFile(file, defines, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target,
                               D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
        if (FAILED(hr))
        {
            WriteGraphicsLog("Display material detail shader (%s): %s\n", entry,
                             errors ? static_cast<const char*>(errors->GetBufferPointer()) : "compile failed");
            return false;
        }
        return true;
    }

    // 内部解像度の G-buffer・TSR 履歴を型付き UAV で読むため、追加フォーマットの読み込みが必要。
    // TSR 入力はルート引数に空きが無いので、ヒープの番号で読む（bindless）。
    bool SupportsDisplayDetailLoads(ID3D12Device* device)
    {
        if (!g_BindlessShaderSettings.Enabled)
        {
            WriteGraphicsLog("Display material detail: bindless resources unavailable; disabled\n");
            return false;
        }
        D3D12_FEATURE_DATA_D3D12_OPTIONS options{};
        if (FAILED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &options, sizeof(options))) ||
            !options.TypedUAVLoadAdditionalFormats)
        {
            WriteGraphicsLog("Display material detail: typed UAV loads unsupported; disabled\n");
            return false;
        }
        return true;
    }

    // マテリアルグラフの微分（fwidth など）とクアッド演算をコンピュートで使うので SM 6.6
    bool CreateDisplayDetailComputePso(DisplayDetailBuild& build, const D3D_SHADER_MACRO* defines)
    {
        ComPtr<ID3DBlob> code;
        if (!CompileDisplayDetailShader(kDisplayDetailComputeShader, "main", "cs_6_6", defines, code))
        {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
        description.pRootSignature = build.OpaqueRoot.Get();
        description.CS = {code->GetBufferPointer(), code->GetBufferSize()};
        if (FAILED(PersistentPsoCache::Compute(build.Device.Get(), description, build.Main)) || !build.Main)
        {
            build.Main.Reset();
            return false;
        }
        return true;
    }

    // No ECS, descriptors or command lists on this worker. The device,
    // signature and feature bits stay fixed even if the scene is replaced.
    DisplayDetailBuild BuildDisplayDetail(DisplayDetailBuild build, RenderFeature::Capabilities caps)
    {
        auto* device = build.Device.Get();
        if (!build.Raster)
        {
            CreateDisplayDetailComputePso(build, nullptr);
            return build;
        }
        const D3D_SHADER_MACRO rasterDefines[] = {{"DISPLAY_DETAIL_RASTER_IDS", "1"}, {nullptr, nullptr}};
        ComPtr<ID3DBlob> vertexShader, pixelShader;
        if (!CreateDisplayDetailComputePso(build, rasterDefines) ||
            !CompileDisplayDetailShader(kDisplayDetailMaskShader, "FullscreenVS", "vs_6_6", nullptr, vertexShader) ||
            !CompileDisplayDetailShader(kDisplayDetailMaskShader, "MaskPS", "ps_6_6", nullptr, pixelShader))
        {
            build.Main.Reset();
            WriteGraphicsLog("Display material detail (raster): PSO creation failed\n");
            return build;
        }
        // 全画面三角形で深度だけを書く（色は書かない）。比較は常に通す
        D3D12_GRAPHICS_PIPELINE_STATE_DESC mask{};
        mask.pRootSignature = build.OpaqueRoot.Get();
        mask.VS = {vertexShader->GetBufferPointer(), vertexShader->GetBufferSize()};
        mask.PS = {pixelShader->GetBufferPointer(), pixelShader->GetBufferSize()};
        mask.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        mask.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        mask.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        mask.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        mask.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        mask.SampleMask = UINT_MAX;
        mask.SampleDesc.Count = 1;
        mask.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        mask.NumRenderTargets = 0;
        mask.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        if (FAILED(PersistentPsoCache::Graphics(device, mask, build.Mask)) || !build.Mask)
        {
            build.Main.Reset();
            build.Mask.Reset();
            WriteGraphicsLog("Display material detail (raster): mask PSO creation failed\n");
            return build;
        }
        // SM 6.10 UAVs of Depth 対応時は深度バッファへ直接書き込むコンピュート版マスクも構築する。
        if (caps.UavOfDepthStencil)
        {
            ComPtr<ID3DBlob> maskComputeShader;
            const char* computeTarget = caps.ShaderModel610 ? "cs_6_10" : "cs_6_6";
            if (CompileDisplayDetailShader(kDisplayDetailMaskShader, "MaskCS", computeTarget, nullptr,
                                           maskComputeShader) &&
                maskComputeShader)
            {
                D3D12_COMPUTE_PIPELINE_STATE_DESC computeMask{};
                computeMask.pRootSignature = build.OpaqueRoot.Get();
                computeMask.CS = {maskComputeShader->GetBufferPointer(), maskComputeShader->GetBufferSize()};
                if (SUCCEEDED(PersistentPsoCache::Compute(device, computeMask, build.ComputeMask)) &&
                    build.ComputeMask)
                {
                    WriteGraphicsLog("Display material detail: UAV of Depth compute mask ready (%s)\n", computeTarget);
                }
                else
                {
                    build.ComputeMask.Reset();
                }
            }
        }
        return build;
    }

    void InstallDisplayDetailRasterFactory(State& data)
    {
        // 時間で動くマテリアルごとの専用版（MaterialGraphSpecialization がグラフを固定してコンパイルする）。
        // 合成の費用の大半はマテリアルグラフのインタープリターなので、専用版があるマテリアルはそちらで評価する
        ComPtr<ID3D12RootSignature> root = data.OpaqueRoot;
        MaterialGraphSpecialization::SetPipelineFactory(
            MaterialGraphSpecialization::Pipeline::DisplayDetail,
            [root](ID3DBlob*, ID3DBlob* compute, ComPtr<ID3D12PipelineState>& output) -> HRESULT {
                if (!compute)
                {
                    return E_INVALIDARG; // 汎用版は自前で持つ（DisplayDetailRasterPSO）
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
                description.pRootSignature = root.Get();
                description.CS = {compute->GetBufferPointer(), compute->GetBufferSize()};
                return PersistentPsoCache::Compute(GraphicsDevice::GetDevice(), description, output);
            });
    }

    bool EnsureDisplayDetailPipeline(State& data, bool raster)
    {
        auto ready = [&]() {
            return raster ? data.DisplayDetailRasterPSO && data.DisplayDetailMaskPSO : data.DisplayDetailPSO != nullptr;
        };
        if (ready())
        {
            return true;
        }

        auto& pending = data.PendingDisplayDetail;
        if (pending.valid())
        {
            if (pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return false; // The existing TSR output is already complete.
            }
            try
            {
                auto build = pending.get();
                if (build.Device.Get() != GraphicsDevice::GetDevice() || build.OpaqueRoot.Get() != data.OpaqueRoot.Get())
                {
                    // Do not install a result built for an old device or layout.
                    (build.Raster ? data.DisplayDetailRasterCompileAttempted : data.DisplayDetailCompileAttempted) = false;
                }
                else if (!build.Main || (build.Raster && !build.Mask))
                {
                    WriteGraphicsLog("Display material detail: build failed, using regular TSR\n");
                }
                else if (build.Raster)
                {
                    data.DisplayDetailRasterPSO = std::move(build.Main);
                    data.DisplayDetailMaskPSO = std::move(build.Mask);
                    data.DisplayDetailMaskComputePSO = std::move(build.ComputeMask);
                    InstallDisplayDetailRasterFactory(data);
                    WriteGraphicsLog("Display material detail (raster): pipeline ready\n");
                }
                else
                {
                    data.DisplayDetailPSO = std::move(build.Main);
                    WriteGraphicsLog("Display material detail: pipeline ready\n");
                }
            }
            catch (...)
            {
                WriteGraphicsLog("Display material detail: worker failed, using regular TSR\n");
            }
            if (ready())
            {
                return true;
            }
        }

        bool& attempted = raster ? data.DisplayDetailRasterCompileAttempted : data.DisplayDetailCompileAttempted;
        if (attempted)
        {
            return false;
        }
        attempted = true;
        auto* device = GraphicsDevice::GetDevice();
        if (!device || !data.OpaqueRoot || (raster && (!data.VisibilityPSO || !data.Signature)) ||
            !SupportsDisplayDetailLoads(device))
        {
            return false;
        }
        try
        {
            DisplayDetailBuild build;
            build.Device = device;
            build.OpaqueRoot = data.OpaqueRoot;
            build.Raster = raster;
            pending = std::async(std::launch::async, BuildDisplayDetail, std::move(build),
                                 GraphicsDevice::GetFeatureCapabilities());
        }
        catch (...)
        {
            WriteGraphicsLog("Display material detail: worker unavailable, using regular TSR\n");
        }
        return false;
    }

    // ラスター版の描き先（表示解像度の三角形 ID と深度）。大きさが変わったときだけ作り直す
    bool EnsureDisplayDetailTargets(State& data, UINT width, UINT height)
    {
        const uint64_t completed = GraphicsDevice::GetCompletedFence();
        std::erase_if(data.RetiredDisplayTargets, [completed](const auto& retired) {
            return retired.first <= completed;
        });
        if (data.DisplayIds)
        {
            const auto desc = data.DisplayIds->GetDesc();
            if (desc.Width == width && desc.Height == height)
            {
                return true;
            }
            // 記録済みのコマンドがまだ読むかもしれないので、GPU が使い終わるまで残す
            const uint64_t fence = GraphicsDevice::GetPendingSubmissionFence();
            data.RetiredDisplayTargets.emplace_back(fence, std::move(data.DisplayIds));
            data.RetiredDisplayTargets.emplace_back(fence, std::move(data.DisplayDepth));
        }
        auto* device = GraphicsDevice::GetDevice();
        if (!data.DisplayIdsRtvHeap)
        {
            D3D12_DESCRIPTOR_HEAP_DESC heap{};
            heap.NumDescriptors = 1;
            heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
            if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&data.DisplayIdsRtvHeap))))
            {
                return false;
            }
            heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
            if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&data.DisplayDepthDsvHeap))))
            {
                data.DisplayIdsRtvHeap.Reset();
                return false;
            }
        }
        const CD3DX12_HEAP_PROPERTIES heapProperties(D3D12_HEAP_TYPE_DEFAULT);
        const auto idFormat = RendererState::GetGBufferFormat(GBufferType::VISIBILITY);
        const auto idDesc = CD3DX12_RESOURCE_DESC::Tex2D(idFormat, width, height, 1, 1, 1, 0,
                                                         D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_CLEAR_VALUE idClear{};
        idClear.Format = idFormat;
        const CD3DX12_CLEAR_VALUE depthClear(DXGI_FORMAT_D32_FLOAT, 0.0f, 0);
        if (FAILED(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &idDesc,
                                                   D3D12_RESOURCE_STATE_RENDER_TARGET, &idClear,
                                                   IID_PPV_ARGS(&data.DisplayIds))))
        {
            data.DisplayIds.Reset();
            data.DisplayDepth.Reset();
            return false;
        }
        data.DisplayDepthHasUav = false;
        const bool wantUavDepth =
            GraphicsDevice::GetFeatureCapabilities().UavOfDepthStencil && data.DisplayDetailMaskComputePSO != nullptr;
        if (wantUavDepth)
        {
            const auto uavDepthDesc = CD3DX12_RESOURCE_DESC::Tex2D(
                DXGI_FORMAT_R32_TYPELESS, width, height, 1, 1, 1, 0,
                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
            if (SUCCEEDED(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &uavDepthDesc,
                                                          D3D12_RESOURCE_STATE_DEPTH_WRITE, &depthClear,
                                                          IID_PPV_ARGS(&data.DisplayDepth))))
            {
                data.DisplayDepthHasUav = true;
            }
        }
        if (!data.DisplayDepth)
        {
            const auto depthDesc = CD3DX12_RESOURCE_DESC::Tex2D(
                DXGI_FORMAT_D32_FLOAT, width, height, 1, 1, 1, 0,
                D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL | D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE);
            if (FAILED(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                                       D3D12_RESOURCE_STATE_DEPTH_WRITE, &depthClear,
                                                       IID_PPV_ARGS(&data.DisplayDepth))))
            {
                data.DisplayIds.Reset();
                data.DisplayDepth.Reset();
                return false;
            }
        }
        data.DisplayIds->SetName(L"Display Material Detail Triangle IDs");
        data.DisplayDepth->SetName(L"Display Material Detail Mask Depth");
        data.DisplayIdsState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        device->CreateRenderTargetView(data.DisplayIds.Get(), nullptr,
                                       data.DisplayIdsRtvHeap->GetCPUDescriptorHandleForHeapStart());
        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
        device->CreateDepthStencilView(data.DisplayDepth.Get(), &dsvDesc,
                                       data.DisplayDepthDsvHeap->GetCPUDescriptorHandleForHeapStart());
        return true;
    }

    // TSR 入力と細部履歴は、シェーダー側でヒープの番号から参照する。
    void BindDisplayDetailInputs(ID3D12Device* device, const GPUDrivenRenderer::DisplayMaterialDetailInputs& inputs,
                                 UINT first, CD3DX12_CPU_DESCRIPTOR_HANDLE cpuFirst, DisplayDetailConstants& constants)
    {
        const UINT increment = FrameConstants::GetCbvIncrementSize();
        device->CreateShaderResourceView(
            inputs.InternalDisplayColor, nullptr,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_INPUT_SRV_OFFSET, increment));
        device->CreateShaderResourceView(
            inputs.TsrDetailHistory, nullptr,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_HISTORY_SRV_OFFSET, increment));
        device->CreateShaderResourceView(
            inputs.InternalNormal, nullptr,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_NORMAL_SRV_OFFSET, increment));
        device->CreateShaderResourceView(
            inputs.InternalMaterial, nullptr,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_MATERIAL_SRV_OFFSET, increment));
        constants.Indices.x = first + RendererState::g_kDISPLAY_DETAIL_INPUT_SRV_OFFSET;
        constants.Base.ConstantPadding = MaterialManager::GraphTime();
        if (MaterialManager::IsAnimatedGraphInUse())
        {
            constants.Indices.x |= kAnimatedGraphInUseBit;
        }
    }

    // resource が null なら null UAV（フォーマットは何でもよいが、型付きの 2D を指定する）。
    void CreateTextureUav(ID3D12Device* device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE handle)
    {
        D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
        view.Format = resource ? resource->GetDesc().Format : DXGI_FORMAT_R8G8B8A8_UNORM;
        view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device->CreateUnorderedAccessView(resource, nullptr, &view, handle);
    }

    // GpuSceneBuffer を一時的に別の状態へ移す（スコープの終わりで元へ戻す）。
    class ScopedBufferState
    {
      public:
        ScopedBufferState(ID3D12GraphicsCommandList* commands, GpuSceneBuffer& buffer, D3D12_RESOURCE_STATES state)
            : m_Commands(commands), m_Buffer(buffer), m_Original(buffer.State)
        {
            Transition(state);
        }
        ~ScopedBufferState()
        {
            Transition(m_Original);
        }
        ScopedBufferState(const ScopedBufferState&) = delete;
        ScopedBufferState& operator=(const ScopedBufferState&) = delete;

      private:
        void Transition(D3D12_RESOURCE_STATES after)
        {
            if (m_Buffer.State != after)
            {
                const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(m_Buffer.Resource(), m_Buffer.State, after);
                m_Commands->ResourceBarrier(1, &barrier);
                m_Buffer.State = after;
            }
        }

        ID3D12GraphicsCommandList* m_Commands;
        GpuSceneBuffer& m_Buffer;
        D3D12_RESOURCE_STATES m_Original;
    };

    // GPU 駆動の不透明描画（GPUDrivenRenderer::Draw）と同じグラフィックスのルート引数。
    void BindGraphicsMaterialRoot(ID3D12GraphicsCommandList* commands, State& data,
                                  D3D12_GPU_DESCRIPTOR_HANDLE constants, D3D12_GPU_DESCRIPTOR_HANDLE uavTable)
    {
        ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
        commands->SetDescriptorHeaps(1, &heap);
        commands->SetGraphicsRootSignature(data.OpaqueRoot.Get());
        NoiseCacheBindings::BindGraphics(commands, NoiseCacheBindings::GpuDrivenRoot);
        commands->SetGraphicsRootDescriptorTable(1, constants);
        commands->SetGraphicsRootShaderResourceView(2, GpuScene::InstanceBuffer()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(3, GpuScene::MaterialBuffer()->GetGPUVirtualAddress());
        commands->SetGraphicsRootShaderResourceView(6, GPUVisibility::ResultBuffer()->GetGPUVirtualAddress());
        commands->SetGraphicsRootDescriptorTable(4, CD3DX12_GPU_DESCRIPTOR_HANDLE(
                                                        heap->GetGPUDescriptorHandleForHeapStart(),
                                                        FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                                        FrameConstants::GetCbvIncrementSize()));
        const uint32_t textureLimits[] = {FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                          static_cast<uint32_t>(TextureManager::GetDefaultTextureIndex()) -
                                              FrameConstants::g_kTEXTURE_SRV_START_INDEX,
                                          GPUVisibility::ShadingDebugMode()};
        commands->SetGraphicsRoot32BitConstants(5, 3, textureLimits, 0);
        uint32_t detail[TerrainDetailSettings::kConstantCount];
        TerrainDetailSettings::Get().Pack(detail, RenderConfiguration::GetResolutionScale());
        commands->SetGraphicsRoot32BitConstants(5, TerrainDetailSettings::kConstantCount, detail, 4);
        commands->SetGraphicsRootConstantBufferView(12, LightingResources::GetCurrentLightConstantBufferAddress());
        commands->SetGraphicsRootDescriptorTable(11, uavTable);
    }

    // ラスター版：表示解像度で三角形 ID を描き直し、その ID でマテリアルを評価して TSR の出力を置き換える。
    //   1. 深度マスク（全画面）：内部解像度の深度で埋め、内部解像度で隠れていた三角形を描き直さない
    //   2. 三角形 ID：このフレームの可視リスト（GPU 駆動のコマンド列）を、ジッターなしの投影で VisibilityPSO で描く
    //   3. 合成（コンピュート）：汎用版のあと、時間で動くマテリアルごとの専用版（グラフを固定したもの）
    void RecordRasterDisplayDetail(ID3D12GraphicsCommandList* commands, State& data,
                                   const GPUDrivenRenderer::DisplayMaterialDetailInputs& inputs, UINT width,
                                   UINT height, UINT first,
                                   CD3DX12_CPU_DESCRIPTOR_HANDLE cpuFirst, CD3DX12_GPU_DESCRIPTOR_HANDLE gpuFirst)
    {
        auto* device = GraphicsDevice::GetDevice();
        const UINT increment = FrameConstants::GetCbvIncrementSize();
        // u0 出力、u1 内部の基本色、u2 内部の発光、u3 TSR 履歴、u4 内部の深度、u5 前フレームの TSR 履歴色
        ID3D12Resource* uavResources[RendererState::g_kDISPLAY_DETAIL_UAVS_PER_FRAME] = {
            inputs.Output, inputs.InternalBaseColor, inputs.InternalEmission, inputs.TsrHistory, inputs.InternalDepth,
            inputs.TsrPreviousHistory};
        for (UINT i = 0; i < RendererState::g_kDISPLAY_DETAIL_UAVS_PER_FRAME; ++i)
        {
            CreateTextureUav(device, uavResources[i], CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, i, increment));
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC idView{};
        idView.Format = RendererState::GetGBufferFormat(GBufferType::VISIBILITY);
        idView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        idView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        idView.Texture2D.MipLevels = 1;
        device->CreateShaderResourceView(
            data.DisplayIds.Get(), &idView,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_ID_SRV_OFFSET, increment));
        if (data.DisplayDepthHasUav && data.DisplayDepth)
        {
            D3D12_UNORDERED_ACCESS_VIEW_DESC depthUav{};
            depthUav.Format = DXGI_FORMAT_R32_FLOAT;
            depthUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            device->CreateUnorderedAccessView(
                data.DisplayDepth.Get(), nullptr, &depthUav,
                CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, RendererState::g_kDISPLAY_DETAIL_DEPTH_UAV_OFFSET, increment));
        }

        // ジッターなしのカメラ：TSR の出力と同じ表示画素の中心で描き、評価する
        DisplayDetailConstants constants{};
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        XMFLOAT4X4 unjittered;
        XMStoreFloat4x4(&unjittered, projection);
        SceneDepth::SetProjectionJitter(unjittered, {});
        constants.Base.View = XMMatrixTranspose(view);
        constants.Base.Projection = XMMatrixTranspose(XMLoadFloat4x4(&unjittered));
        constants.Base.ViewportSize = {static_cast<float>(width), static_cast<float>(height)};
        const auto cameraEntity = Camera::GetCameraEntity();
        if (ComponentManager::HasComponent<TransformComponent>(cameraEntity))
        {
            constants.Base.CameraPos = ComponentManager::GetComponentUnchecked<TransformComponent>(cameraEntity).Position;
        }
        constants.Params = {inputs.JitterUv.x, inputs.JitterUv.y, inputs.Strength, inputs.Exposure};
        BindDisplayDetailInputs(device, inputs, first, cpuFirst, constants);
        // 専用版のあるマテリアル（汎用版はこれらの画素を飛ばす）
        std::vector<MaterialGraphSpecialization::NativeMaterial> specialized;
        for (const auto& material :
             MaterialGraphSpecialization::BuildDisplayDetailMaterials(kMaxSpecializedDisplayDetailMaterials))
        {
            if (material.Material > kMaxPackedDisplayDetailMaterial)
            {
                continue;
            }
            const uint32_t packed = material.Material + 1u;
            const size_t slot = specialized.size();
            uint32_t& word = slot < 2 ? constants.Indices.y : constants.Indices.z;
            word |= packed << ((slot & 1u) * 16u);
            specialized.push_back(material);
        }
        const auto constantsHandle = FrameConstants::AllocateTransientConstantBuffer(&constants, sizeof(constants));

        constexpr auto pixelRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        constexpr auto computeRead = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        constexpr auto anyRead = pixelRead | computeRead;
        constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        D3D12_RESOURCE_BARRIER barriers[15] = {
            inputs.OutputState == uav
                ? CD3DX12_RESOURCE_BARRIER::UAV(inputs.Output)
                : CD3DX12_RESOURCE_BARRIER::Transition(inputs.Output, inputs.OutputState, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.TsrHistory, inputs.TsrHistoryState, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.TsrPreviousHistory, computeRead, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.TsrDetailHistory, computeRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalBaseColor, pixelRead, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalNormal, pixelRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalMaterial, pixelRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalEmission, pixelRead, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalDepth, pixelRead, uav),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.SceneLighting, pixelRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalDisplayColor, pixelRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(GpuScene::InstanceBuffer(), computeRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(GpuScene::MaterialBuffer(), computeRead, anyRead),
            CD3DX12_RESOURCE_BARRIER::Transition(GPUVisibility::ResultBuffer(), computeRead, anyRead),
            {}};
        constexpr UINT kSharedBarrierCount = 14;
        UINT enterBarrierCount = kSharedBarrierCount;
        if (data.DisplayIdsState != D3D12_RESOURCE_STATE_RENDER_TARGET)
        {
            barriers[enterBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                data.DisplayIds.Get(), data.DisplayIdsState, D3D12_RESOURCE_STATE_RENDER_TARGET);
            data.DisplayIdsState = D3D12_RESOURCE_STATE_RENDER_TARGET;
        }
        commands->ResourceBarrier(enterBarrierCount, barriers);
        {
            RenderProfiler::ScopedEvent profile("Display Detail Triangle IDs", commands);
            struct BufferTransition
            {
                GpuSceneBuffer* Buffer;
                D3D12_RESOURCE_STATES Previous;
                D3D12_RESOURCE_STATES Target;
            };
            BufferTransition rasterBuffers[4] = {
                {&Frame().Commands, Frame().Commands.State, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT},
                {&Frame().Count, Frame().Count.State, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT},
                {&data.Vertices, data.Vertices.State, D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER},
                {&data.Indices, data.Indices.State, D3D12_RESOURCE_STATE_INDEX_BUFFER}};
            D3D12_RESOURCE_BARRIER rasterEnter[4]{};
            UINT rasterEnterCount = 0;
            for (auto& entry : rasterBuffers)
            {
                if (entry.Buffer && entry.Buffer->Resource() && entry.Previous != entry.Target)
                {
                    rasterEnter[rasterEnterCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                        entry.Buffer->Resource(), entry.Previous, entry.Target);
                    entry.Buffer->State = entry.Target;
                }
            }
            if (rasterEnterCount > 0)
            {
                commands->ResourceBarrier(rasterEnterCount, rasterEnter);
            }
            const auto rtv = data.DisplayIdsRtvHeap->GetCPUDescriptorHandleForHeapStart();
            const auto dsv = data.DisplayDepthDsvHeap->GetCPUDescriptorHandleForHeapStart();
            const float noTriangle[4] = {};
            commands->ClearRenderTargetView(rtv, noTriangle, 0, nullptr);
            const D3D12_VIEWPORT viewport{0.0f, 0.0f, float(width), float(height), 0.0f, 1.0f};
            const D3D12_RECT scissor{0, 0, LONG(width), LONG(height)};
            commands->RSSetViewports(1, &viewport);
            commands->RSSetScissorRects(1, &scissor);
            BindGraphicsMaterialRoot(commands, data, constantsHandle, gpuFirst);
            commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            // 1. 深度マスク（SM 6.10 UAVs of Depth 対応時はコンピュートで直接深度へ書き込む）
            if (data.DisplayDepthHasUav && data.DisplayDetailMaskComputePSO)
            {
                const auto toUav = CD3DX12_RESOURCE_BARRIER::Transition(
                    data.DisplayDepth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                commands->ResourceBarrier(1, &toUav);
                ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
                commands->SetDescriptorHeaps(1, &heap);
                commands->SetComputeRootSignature(data.OpaqueRoot.Get());
                commands->SetPipelineState(data.DisplayDetailMaskComputePSO.Get());
                commands->SetComputeRootDescriptorTable(1, constantsHandle);
                commands->SetComputeRootDescriptorTable(11, gpuFirst);
                commands->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
                const auto toDepth = CD3DX12_RESOURCE_BARRIER::Transition(
                    data.DisplayDepth.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                commands->ResourceBarrier(1, &toDepth);
                // 後続の三角形 ID 描画に向けてグラフィックスのルート状態を再バインドする。
                BindGraphicsMaterialRoot(commands, data, constantsHandle, gpuFirst);
            }
            else
            {
                commands->OMSetRenderTargets(0, nullptr, FALSE, &dsv);
                commands->SetPipelineState(data.DisplayDetailMaskPSO.Get());
                commands->DrawInstanced(3, 1, 0, 0);
            }
            // 2. 三角形 ID（マスクで残った画素だけピクセルシェーダーが走る）
            commands->OMSetRenderTargets(1, &rtv, FALSE, &dsv);
            commands->SetPipelineState(data.VisibilityPSO.Get());
            const D3D12_VERTEX_BUFFER_VIEW vb{data.Vertices.Resource()->GetGPUVirtualAddress(),
                                              static_cast<UINT>(data.CpuVertices.size() * sizeof(StaticModelVertex)),
                                              sizeof(StaticModelVertex)};
            const D3D12_INDEX_BUFFER_VIEW ib{data.Indices.Resource()->GetGPUVirtualAddress(),
                                             static_cast<UINT>(data.CpuIndices.size() * 4), DXGI_FORMAT_R32_UINT};
            commands->IASetVertexBuffers(0, 1, &vb);
            commands->IASetIndexBuffer(&ib);
            commands->ExecuteIndirect(data.Signature.Get(), Frame().Commands.Capacity(), Frame().Commands.Resource(), 0,
                                      Frame().Count.Resource(), 0);
            D3D12_RESOURCE_BARRIER rasterExit[4]{};
            UINT rasterExitCount = 0;
            for (auto& entry : rasterBuffers)
            {
                if (entry.Buffer && entry.Buffer->Resource() && entry.Previous != entry.Target)
                {
                    rasterExit[rasterExitCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                        entry.Buffer->Resource(), entry.Target, entry.Previous);
                    entry.Buffer->State = entry.Previous;
                }
            }
            if (rasterExitCount > 0)
            {
                commands->ResourceBarrier(rasterExitCount, rasterExit);
            }
        }
        {
            const auto toRead = CD3DX12_RESOURCE_BARRIER::Transition(
                data.DisplayIds.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            commands->ResourceBarrier(1, &toRead);
            data.DisplayIdsState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        }
        {
            // 3. 合成
            ScopedGeometryRead geometryRead(commands, data);
            BindMaterialEvaluationRoot(commands, data, data.DisplayDetailRasterPSO.Get(), constantsHandle);
            commands->SetComputeRootDescriptorTable(
                10, CD3DX12_GPU_DESCRIPTOR_HANDLE(gpuFirst, RendererState::g_kDISPLAY_DETAIL_ID_SRV_OFFSET, increment));
            commands->SetComputeRootDescriptorTable(13, inputs.SceneLightingSrv);
            commands->SetComputeRootDescriptorTable(11, gpuFirst);
            const UINT groupsX = (width + 7) / 8, groupsY = (height + 7) / 8;
            commands->Dispatch(groupsX, groupsY, 1); // 汎用版
            // 専用版：受け持つマテリアルの画素だけ。各画素を書くのはどれか 1 つの dispatch なので、間の障壁は要らない
            for (const auto& material : specialized)
            {
                DisplayDetailConstants own = constants;
                own.Indices.w = material.Material + 1u;
                commands->SetPipelineState(material.Pso);
                commands->SetComputeRootDescriptorTable(
                    1, FrameConstants::AllocateTransientConstantBuffer(&own, sizeof(own)));
                commands->Dispatch(groupsX, groupsY, 1);
            }
        }
        D3D12_RESOURCE_BARRIER exitBarriers[14]{};
        UINT exitBarrierCount = 0;
        for (UINT index = 0; index < kSharedBarrierCount; ++index)
        {
            if (barriers[index].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION)
            {
                D3D12_RESOURCE_BARRIER restored = barriers[index];
                std::swap(restored.Transition.StateBefore, restored.Transition.StateAfter);
                exitBarriers[exitBarrierCount++] = restored;
            }
        }
        if (exitBarrierCount > 0)
        {
            commands->ResourceBarrier(exitBarrierCount, exitBarriers);
        }
    }
}

bool GPUDrivenRenderer::ResolveDisplayMaterialDetail(ID3D12GraphicsCommandList* commands,
                                                     const DisplayMaterialDetailInputs& inputs)
{
    auto& data = Data();
    // このフレームに Visibility 解決が走っていなければ、Visibility バッファの三角形 ID は古いので使わない。
    const bool resolvedThisFrame = data.VisibilityResolvedThisFrame;
    data.VisibilityResolvedThisFrame = false;
    // Slot capacity survives scene changes. With no live instances there are no
    // triangle IDs for either detail path, so preserve the regular TSR output.
    if (!commands || !data.Active || GpuScene::Statistics().ActiveInstances == 0 ||
        inputs.Strength <= 0.0f || !inputs.Output || !inputs.TsrHistory ||
        !inputs.TsrDetailHistory || !inputs.TsrPreviousHistory || !inputs.InternalBaseColor || !inputs.InternalEmission ||
        !inputs.InternalNormal || !inputs.InternalMaterial || !inputs.SceneLighting || !inputs.InternalDisplayColor)
    {
        return false;
    }
    const auto outputDesc = inputs.Output->GetDesc();
    const auto historyDesc = inputs.TsrHistory->GetDesc();
    const auto internalDesc = inputs.InternalBaseColor->GetDesc();
    if (historyDesc.Width != outputDesc.Width || historyDesc.Height != outputDesc.Height ||
        (internalDesc.Width >= outputDesc.Width && internalDesc.Height >= outputDesc.Height) ||
        !(outputDesc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS))
    {
        return false;
    }
    if ((resolvedThisFrame ? !inputs.Visibility : !inputs.InternalDepth) ||
        !EnsureDisplayDetailPipeline(data, !resolvedThisFrame))
    {
        return false;
    }
    const UINT width = static_cast<UINT>(outputDesc.Width), height = outputDesc.Height;
    if (!resolvedThisFrame && !EnsureDisplayDetailTargets(data, width, height))
    {
        return false;
    }
    RenderProfiler::ScopedEvent profile("Display Material Detail", commands);
    auto* device = GraphicsDevice::GetDevice();
    ID3D12DescriptorHeap* heap = FrameConstants::GetCbvHeap();
    const UINT increment = FrameConstants::GetCbvIncrementSize();
    const UINT first = RendererState::g_kDISPLAY_DETAIL_DESCRIPTOR_START +
                       (inputs.FrameSlot % RendererState::g_kFRAME_COUNT) *
                           RendererState::g_kDISPLAY_DETAIL_DESCRIPTORS_PER_FRAME;
    const CD3DX12_CPU_DESCRIPTOR_HANDLE cpuFirst(heap->GetCPUDescriptorHandleForHeapStart(), first, increment);
    const CD3DX12_GPU_DESCRIPTOR_HANDLE gpuFirst(heap->GetGPUDescriptorHandleForHeapStart(), first, increment);
    if (!resolvedThisFrame)
    {
        RecordRasterDisplayDetail(commands, data, inputs, width, height, first, cpuFirst, gpuFirst);
        return true;
    }

    // u0 出力、u1 内部の基本色、u2 内部の発光、u3 TSR 履歴、u4 null、u5 前フレームの TSR 履歴色
    ID3D12Resource* uavResources[RendererState::g_kDISPLAY_DETAIL_UAVS_PER_FRAME] = {
        inputs.Output, inputs.InternalBaseColor, inputs.InternalEmission, inputs.TsrHistory, nullptr,
        inputs.TsrPreviousHistory};
    for (UINT i = 0; i < RendererState::g_kDISPLAY_DETAIL_UAVS_PER_FRAME; ++i)
    {
        CreateTextureUav(device, uavResources[i], CD3DX12_CPU_DESCRIPTOR_HANDLE(cpuFirst, i, increment));
    }

    constexpr auto pixelRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto anyRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    D3D12_RESOURCE_BARRIER barriers[] = {
        inputs.OutputState == uav
            ? CD3DX12_RESOURCE_BARRIER::UAV(inputs.Output)
            : CD3DX12_RESOURCE_BARRIER::Transition(inputs.Output, inputs.OutputState, uav),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.TsrHistory, inputs.TsrHistoryState, uav),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.TsrPreviousHistory,
                                             D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, uav),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalBaseColor, pixelRead, uav),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalNormal, pixelRead, anyRead),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalMaterial, pixelRead, anyRead),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalEmission, pixelRead, uav),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.Visibility, pixelRead, anyRead),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.SceneLighting, pixelRead, anyRead),
        CD3DX12_RESOURCE_BARRIER::Transition(inputs.InternalDisplayColor, pixelRead, anyRead)};
    commands->ResourceBarrier(_countof(barriers), barriers);
    {
        ScopedGeometryRead geometryRead(commands, data);
        DisplayDetailConstants constants{};
        constants.Base = data.LastResolveConstants;
        constants.Base.ViewportSize = {static_cast<float>(width), static_cast<float>(height)};
        constants.Params = {inputs.JitterUv.x, inputs.JitterUv.y, inputs.Strength, inputs.Exposure};
        BindDisplayDetailInputs(device, inputs, first, cpuFirst, constants);
        BindMaterialEvaluationRoot(commands, data, data.DisplayDetailPSO.Get(),
                                   FrameConstants::AllocateTransientConstantBuffer(&constants, sizeof(constants)));
        commands->SetComputeRootDescriptorTable(10, inputs.VisibilitySrv);
        commands->SetComputeRootDescriptorTable(13, inputs.SceneLightingSrv);
        commands->SetComputeRootDescriptorTable(11, gpuFirst);
        commands->Dispatch((width + 7) / 8, (height + 7) / 8, 1);
    }
    D3D12_RESOURCE_BARRIER exitBarriers[_countof(barriers)]{};
    UINT exitBarrierCount = 0;
    for (const auto& barrier : barriers)
    {
        if (barrier.Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION)
        {
            D3D12_RESOURCE_BARRIER restored = barrier;
            std::swap(restored.Transition.StateBefore, restored.Transition.StateAfter);
            exitBarriers[exitBarrierCount++] = restored;
        }
    }
    if (exitBarrierCount > 0)
    {
        commands->ResourceBarrier(exitBarrierCount, exitBarriers);
    }
    return true;
}

