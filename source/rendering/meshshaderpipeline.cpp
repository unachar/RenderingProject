#include "pch.h"
#include "meshshaderpipeline.h"
#include "dxccompiler.h"
#include "shaderpipelines.h"
#include "renderersettings.h"
#include "occlusionculling.h"
#include "rendertargets.h"
#include "visibilitybuffer.h"
#include "cpuculling.h"
#include "meshdispatch.h"
#include "graphicslog.h"
#include "persistentpsocache.h"
#include "frameconstants.h"
#include "gpuobjectculling.h"
#include "materialbindings.h"
#include "scenepasses.h"
#include "texturemanager.h"
#include "meshshader/meshshaderrenderer.h"
#include "virtualgeometry/virtualgeometrymeshnodes.h"
#include "virtualgeometry/virtualgeometrytraversal.h"

static ComPtr<ID3D12Device> g_Device;
static ComPtr<ID3D12RootSignature> g_RootSignature;
static ComPtr<ID3D12PipelineState> g_PipelineState;
static ComPtr<ID3D12PipelineState> g_GeometryPipelineState;
static MeshShaderPipeline::Statistics g_Statistics;
static UINT g_PageLimit = MeshDispatch::GroupsPerPage;
static bool g_FeatureSupported = false;

namespace
{
    constexpr UINT kPlaneCandidateLimit = 256;
    constexpr UINT kPlaneBatchLimit = kPlaneCandidateLimit / 2;
    constexpr UINT kPlaneCommandStride =
        sizeof(D3D12_GPU_VIRTUAL_ADDRESS) + sizeof(UINT) + sizeof(D3D12_DISPATCH_MESH_ARGUMENTS);
    constexpr UINT kPlaneCountOffset = kPlaneCandidateLimit * kPlaneCommandStride;

    struct PlaneCandidate
    {
        D3D12_GPU_VIRTUAL_ADDRESS ObjectConstants;
        UINT Entity;
        UINT MeshletBase = 0;
    };

    struct PlaneBatchRange
    {
        UINT First;
        UINT Count;
        UINT Meshlets;
        UINT Padding = 0;
    };

    struct PlaneBatchBuffers
    {
        ComPtr<ID3D12Resource> Upload;
        ComPtr<ID3D12Resource> Commands;
    };

    static_assert(sizeof(PlaneCandidate) == 16 && sizeof(PlaneBatchRange) == 16 && kPlaneCommandStride == 24);
    constexpr UINT kPlaneRangeOffset = kPlaneCandidateLimit * sizeof(PlaneCandidate);
    // One allocation per swap-chain slot and occlusion phase. Both phases can be in flight together.
    std::array<std::array<PlaneBatchBuffers, 2>, RendererState::g_kFRAME_COUNT> g_PlaneBuffers;
    UINT g_PlaneBufferIndex = 0;
    ComPtr<ID3D12RootSignature> g_PlaneDrawRoot, g_PlaneCullRoot;
    ComPtr<ID3D12PipelineState> g_PlaneDrawPso, g_PlaneCullPso;
    ComPtr<ID3D12CommandSignature> g_PlaneCommandSignature;
}

template <D3D12_PIPELINE_STATE_SUBOBJECT_TYPE Type, typename T> struct alignas(void*) StreamSubobject
{
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE TypeValue = Type;
    T Value{};
    StreamSubobject() = default;

    StreamSubobject(const T& value) : Value(value) {}

    StreamSubobject& operator=(const T& value)
    {
        Value = value;
        return *this;
    }
};

struct MeshPipelineStream
{
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE, ID3D12RootSignature*> RootSignature;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS, D3D12_SHADER_BYTECODE> AmplificationShader;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS, D3D12_SHADER_BYTECODE> MeshShader;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS, D3D12_SHADER_BYTECODE> PixelShader;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND, D3D12_BLEND_DESC> Blend;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK, UINT> SampleMask;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER, D3D12_RASTERIZER_DESC> Rasterizer;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL, D3D12_DEPTH_STENCIL_DESC> DepthStencil;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY, D3D12_PRIMITIVE_TOPOLOGY_TYPE> Topology;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS, D3D12_RT_FORMAT_ARRAY> RenderTargets;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT, DXGI_FORMAT> DepthFormat;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC, DXGI_SAMPLE_DESC> SampleDescription;
    StreamSubobject<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO, D3D12_CACHED_PIPELINE_STATE> CachedPso;
};

bool CompileShader(const wchar_t* path, const char* entry, const char* target, ComPtr<ID3DBlob>& output)
{
    ComPtr<ID3DBlob> errors;
    // The shared material evaluator is too large for practical unoptimized driver compilation.
    // Keep shader symbols in Debug while using the same optimized GPU program as Release.
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
#if defined(_DEBUG)
    flags |= D3DCOMPILE_DEBUG;
#endif
    HRESULT hr = DxcCompileFromFileCompat(path, nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, target, flags, 0,
                                          &output, &errors);
    if (errors && errors->GetBufferSize() > 1)
    {
        Debug::Log("%s\n", static_cast<const char*>(errors->GetBufferPointer()));
        WriteGraphicsLog("Mesh shaders: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
    }
    return SUCCEEDED(hr) && output;
}

uint32_t FloatBits(float value)
{
    uint32_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool InitializePlaneBatches(ID3D12Device2* device, const D3D12_ROOT_SIGNATURE_DESC& modelLayout,
                                   MeshPipelineStream stream)
{
    // ExecuteIndirect can write a root CBV. Changing the unused instancing SRV to a table
    // recovers the extra DWORD so this variant fits the model root signature budget.
    std::vector<D3D12_ROOT_PARAMETER> parameters(modelLayout.pParameters,
                                                modelLayout.pParameters + modelLayout.NumParameters);
    parameters[0] = CD3DX12_ROOT_PARAMETER{};
    CD3DX12_ROOT_PARAMETER::InitAsConstantBufferView(parameters[0], 0);
    const CD3DX12_DESCRIPTOR_RANGE instanceRange(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0, 2);
    CD3DX12_ROOT_PARAMETER::InitAsDescriptorTable(parameters[9], 1, &instanceRange);
    auto drawLayout = modelLayout;
    drawLayout.pParameters = parameters.data();
    const auto createRoot = [&](const D3D12_ROOT_SIGNATURE_DESC& layout, ComPtr<ID3D12RootSignature>& root) {
        ComPtr<ID3DBlob> bytes, errors;
        return SUCCEEDED(D3D12SerializeRootSignature(&layout, D3D_ROOT_SIGNATURE_VERSION_1, &bytes, &errors)) &&
               SUCCEEDED(PersistentPsoCache::CreateRootSignature(device, 0, bytes->GetBufferPointer(), bytes->GetBufferSize(),
                                                     IID_PPV_ARGS(&root)));
    };
    if (!createRoot(drawLayout, g_PlaneDrawRoot))
    {
        return false;
    }
    stream.RootSignature = g_PlaneDrawRoot.Get();
    stream.CachedPso = D3D12_CACHED_PIPELINE_STATE{};
    // キャッシュ経由（PSDB / CachedPSO と、RT Clusters 用の PSO フラグを共通に扱う）
    if (FAILED(PersistentPsoCache::Mesh(device, stream, g_PlaneDrawPso, stream.AmplificationShader.Value)))
    {
        return false;
    }

    D3D12_INDIRECT_ARGUMENT_DESC arguments[3]{};
    arguments[0].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW;
    arguments[0].ConstantBufferView.RootParameterIndex = 0;
    arguments[1].Type = D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT;
    arguments[1].Constant.RootParameterIndex = 13;
    arguments[1].Constant.DestOffsetIn32BitValues = 15;
    arguments[1].Constant.Num32BitValuesToSet = 1;
    arguments[2].Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH;
    const D3D12_COMMAND_SIGNATURE_DESC signature{kPlaneCommandStride, _countof(arguments), arguments, 0};
    if (FAILED(device->CreateCommandSignature(&signature, g_PlaneDrawRoot.Get(), IID_PPV_ARGS(&g_PlaneCommandSignature))))
    {
        return false;
    }
    CD3DX12_ROOT_PARAMETER cullParameters[5];
    cullParameters[0].InitAsShaderResourceView(0);
    cullParameters[1].InitAsShaderResourceView(1);
    cullParameters[2].InitAsShaderResourceView(2);
    cullParameters[3].InitAsUnorderedAccessView(0);
    cullParameters[4].InitAsConstants(2, 0);
    const CD3DX12_ROOT_SIGNATURE_DESC cullLayout(_countof(cullParameters), cullParameters);
    ComPtr<ID3DBlob> compute;
    if (!createRoot(cullLayout, g_PlaneCullRoot) ||
        !CompileShader(L"shader/hlsl/ChunkDispatchCS.hlsl", "main", "cs_6_0", compute))
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC cullPipeline{};
    cullPipeline.pRootSignature = g_PlaneCullRoot.Get();
    cullPipeline.CS = CD3DX12_SHADER_BYTECODE(compute.Get());
    return SUCCEEDED(PersistentPsoCache::Compute(device, cullPipeline, g_PlaneCullPso));
}

bool MeshShaderPipeline::Initialize(ID3D12Device* device, ID3D12RootSignature* rootSignature,
                                    const D3D12_ROOT_SIGNATURE_DESC& modelLayout)
{
    Shutdown();
    if (!device || !rootSignature)
    {
        WriteGraphicsLog("Mesh shaders: missing device or root signature\n");
        return false;
    }
    g_Device = device;
    g_RootSignature = rootSignature;
    char validationLimit[16]{};
    const DWORD length =
        GetEnvironmentVariableA("DX12_VALIDATION_MESH_PAGE_LIMIT", validationLimit, sizeof(validationLimit));
    g_PageLimit = length > 0 && length < sizeof(validationLimit)
                      ? clamp(static_cast<UINT>(strtoul(validationLimit, nullptr, 10)), 1u, MeshDispatch::GroupsPerPage)
                      : MeshDispatch::GroupsPerPage;
    D3D12_FEATURE_DATA_D3D12_OPTIONS7 options7{};
    g_FeatureSupported =
        SUCCEEDED(device->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS7, &options7, sizeof(options7))) &&
        options7.MeshShaderTier != D3D12_MESH_SHADER_TIER_NOT_SUPPORTED;
    WriteGraphicsLog("Mesh shaders: hardware tier=%u compiler=%u\n", static_cast<UINT>(options7.MeshShaderTier),
                     static_cast<UINT>(DxcRuntimeCompilerIsAvailable()));
    if (!g_FeatureSupported || !DxcRuntimeCompilerIsAvailable())
    {
        return false;
    }

    ComPtr<ID3DBlob> amplificationShader;
    ComPtr<ID3DBlob> meshShader;
    ComPtr<ID3DBlob> pixelShader;
    if (!CompileShader(L"shader/hlsl/MeshVisibility.hlsl", "ASMain", "as_6_5", amplificationShader) ||
        !CompileShader(L"shader/hlsl/MeshVisibility.hlsl", "MSMain", "ms_6_5", meshShader) ||
        !CompileShader(L"shader/hlsl/MeshVisibilityPS.hlsl", "PSMain", "ps_6_0", pixelShader))
    {
        g_FeatureSupported = false;
        WriteGraphicsLog("Mesh shaders: shader compilation failed\n");
        return false;
    }

    D3D12_RT_FORMAT_ARRAY renderTargets{};
    renderTargets.NumRenderTargets = 1;
    renderTargets.RTFormats[0] = DXGI_FORMAT_R32G32B32A32_UINT;
    MeshPipelineStream stream{};
    stream.RootSignature = rootSignature;
    stream.AmplificationShader =
        D3D12_SHADER_BYTECODE{amplificationShader->GetBufferPointer(), amplificationShader->GetBufferSize()};
    stream.MeshShader = D3D12_SHADER_BYTECODE{meshShader->GetBufferPointer(), meshShader->GetBufferSize()};
    stream.PixelShader = D3D12_SHADER_BYTECODE{pixelShader->GetBufferPointer(), pixelShader->GetBufferSize()};
    stream.Blend = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
    stream.SampleMask = UINT_MAX;
    stream.Rasterizer = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
    stream.DepthStencil = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
    stream.DepthStencil.Value.DepthFunc = D3D12_COMPARISON_FUNC_GREATER;
    stream.Topology = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    stream.RenderTargets = renderTargets;
    stream.DepthFormat = DXGI_FORMAT_D32_FLOAT;
    stream.SampleDescription = DXGI_SAMPLE_DESC{1, 0};

    ComPtr<ID3D12Device2> device2;
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device2))) ||
        FAILED(PersistentPsoCache::Mesh(device2.Get(), stream, g_PipelineState, stream.AmplificationShader.Value)))
    {
        g_FeatureSupported = false;
        WriteGraphicsLog("Mesh shaders: visibility pipeline creation failed\n");
        return false;
    }
    if (!CompileShader(L"shader/hlsl/GeometryPS.hlsl", "main", "ps_6_0", pixelShader))
    {
        return false;
    }
    stream.PixelShader = D3D12_SHADER_BYTECODE{pixelShader->GetBufferPointer(), pixelShader->GetBufferSize()};
    renderTargets.NumRenderTargets = RendererState::g_kGEOMETRY_GBUFFER_COUNT;
    for (UINT index = 0; index < renderTargets.NumRenderTargets; ++index)
    {
        renderTargets.RTFormats[index] = RenderTargets::GetGBufferFormat(static_cast<GBufferType>(index));
    }
    stream.RenderTargets = renderTargets;
    if (FAILED(PersistentPsoCache::Mesh(device2.Get(), stream, g_GeometryPipelineState,
                                     stream.AmplificationShader.Value)))
    {
        return false;
    }
    WriteGraphicsLog("Mesh shaders: visibility and MRT pipelines ready\n");
    {
        // チャンク地形の mesh nodes（TerrainMeshNodes.hlsl）：上の AS/MS の PSO と同じルート・固定機能・ピクセルシェーダー
        // （ここでは geometry 用の stream が最後の状態。visibility 用は作り直す）
        VirtualGeometryMeshNodes::TerrainDesc terrain;
        terrain.Root = rootSignature;
        terrain.GeometryPixel = pixelShader;
        terrain.Blend = stream.Blend.Value;
        terrain.Rasterizer = stream.Rasterizer.Value;
        terrain.Depth = stream.DepthStencil.Value;
        terrain.GeometryTargets = renderTargets;
        terrain.VisibilityTargets.NumRenderTargets = 1;
        terrain.VisibilityTargets.RTFormats[0] = DXGI_FORMAT_R32G32B32A32_UINT;
        terrain.DepthFormat = stream.DepthFormat.Value;
        ComPtr<ID3DBlob> visibilityPixel;
        if (CompileShader(L"shader/hlsl/MeshVisibilityPS.hlsl", "PSMain", "ps_6_0", visibilityPixel))
        {
            terrain.VisibilityPixel = visibilityPixel;
            VirtualGeometryMeshNodes::ConfigureTerrain(terrain);
        }
    }
    WriteGraphicsLog("Plane chunk indirect batches: %s\n",
                     InitializePlaneBatches(device2.Get(), modelLayout, stream) ? "ready" : "direct draw fallback");
    return true;
}

void MeshShaderPipeline::Shutdown()
{
    g_PlaneBuffers = {};
    g_PlaneCommandSignature.Reset();
    g_PlaneCullPso.Reset();
    g_PlaneDrawPso.Reset();
    g_PlaneCullRoot.Reset();
    g_PlaneDrawRoot.Reset();
    g_PipelineState.Reset();
    g_GeometryPipelineState.Reset();
    g_RootSignature.Reset();
    g_Device.Reset();
    g_FeatureSupported = false;
}

bool MeshShaderPipeline::IsSupported()
{
    return IsAvailable() && RendererSettings::GetMeshShadersEnabled();
}

bool MeshShaderPipeline::IsAvailable()
{
    return g_FeatureSupported && g_PipelineState && g_GeometryPipelineState;
}

void MeshShaderPipeline::BeginFrame()
{
    g_Statistics = {};
    g_PlaneBufferIndex = 0;
    // チャンク地形の mesh nodes（未作成のバリアントの作成を依頼する。できるまでは従来の AS/MS で描く）
    if (IsAvailable())
    {
        VirtualGeometryMeshNodes::BeginTerrainFrame();
    }
}

const MeshShaderPipeline::Statistics& MeshShaderPipeline::GetStatistics()
{
    return g_Statistics;
}

static bool BindMeshGeometry(ID3D12GraphicsCommandList* commandList, const MeshShaderPipeline::Geometry& geometry,
                             const XMFLOAT3& localCenter, const XMFLOAT3& localExtents)
{
    commandList->SetGraphicsRootShaderResourceView(11, geometry.VertexView.BufferLocation);
    const bool cachedBounds = !geometry.Indices && geometry.MeshletBounds != 0;
    const auto indexOrBounds = geometry.Indices ? geometry.IndexView.BufferLocation :
        (cachedBounds ? geometry.MeshletBounds : geometry.VertexView.BufferLocation);
    commandList->SetGraphicsRootShaderResourceView(12, indexOrBounds);
    const bool frustumEnabled = RenderCulling::GetSettings().ObjectFrustumCulling;
    const bool debugMeshletColors =
        MeshShaderRenderer::GetSettings().Colors ||
        VirtualGeometryTraversal::GetSettings().View == VirtualGeometryTraversal::DebugView::Cluster;
    const UINT dispatchFlags = (frustumEnabled ? 1u : 0u) | (debugMeshletColors ? 2u : 0u);
    const UINT constants[16] = {geometry.ElementCount,
                               geometry.Indices ? static_cast<UINT>(geometry.IndexView.Format == DXGI_FORMAT_R16_UINT)
                                                : (cachedBounds ? (geometry.Pooled ? 4u : 3u) : 2u),
                               OcclusionCulling::GetPhase(),
                               static_cast<UINT>(OcclusionCulling::HasPrevious()),
                               static_cast<UINT>(OcclusionCulling::HasCurrent()),
                               OcclusionCulling::GetWidth(), OcclusionCulling::GetHeight(), OcclusionCulling::GetMipCount(),
                               FloatBits(localCenter.x), FloatBits(localCenter.y), FloatBits(localCenter.z),
                               dispatchFlags,
                               FloatBits(localExtents.x), FloatBits(localExtents.y), FloatBits(localExtents.z), 0u};
    commandList->SetGraphicsRoot32BitConstants(13, _countof(constants), constants, 0);
    commandList->SetGraphicsRootDescriptorTable(14, OcclusionCulling::GetPreviousSrv());
    commandList->SetGraphicsRootDescriptorTable(15, OcclusionCulling::GetCurrentSrv());
    return cachedBounds;
}

bool MeshShaderPipeline::CanBatchPlanes()
{
    // mesh nodes が使えるときは、ExecuteIndirect のバッチ（ルート CBV をコマンドごとに差し替える）を使わず、
    // タイルごとに DispatchGraph で描く（Work Graph はルート引数をレコードごとに変えられないため）
    return IsSupported() && g_PlaneCullPso && g_PlaneDrawPso && g_PlaneCommandSignature &&
           !(RendererSettings::GetComputeGBufferEnabled() && VisibilityBuffer::IsAvailable()) &&
           !VirtualGeometryMeshNodes::Ready(VirtualGeometryMeshNodes::Variant::TerrainGeometry);
}

bool MeshShaderPipeline::DrawPlaneBatches(ID3D12GraphicsCommandList* commandList, int cullView,
                                         std::span<const PlaneBatch> batches)
{
    if (!commandList || !CanBatchPlanes() || batches.empty() || batches.size() > kPlaneBatchLimit ||
        g_PlaneBufferIndex >= g_PlaneBuffers.front().size())
    {
        return false;
    }
    std::vector<PlaneCandidate> candidates;
    std::vector<PlaneBatchRange> ranges;
    for (const auto& batch : batches)
    {
        const UINT meshlets = MeshDispatch::MeshletCount(batch.Mesh.ElementCount);
        if (!meshlets || meshlets > g_PageLimit || batch.Entities.size() < 2 ||
            candidates.size() + batch.Entities.size() > kPlaneCandidateLimit)
        {
            return false;
        }
        ranges.push_back({static_cast<UINT>(candidates.size()), static_cast<UINT>(batch.Entities.size()), meshlets});
        if (batch.Mesh.Pooled && batch.MeshletBases.size() != batch.Entities.size())
        {
            return false;
        }
        for (size_t i = 0; i < batch.Entities.size(); ++i)
        {
            const UINT entity = batch.Entities[i];
            candidates.push_back({FrameConstants::GetConstantBufferAddress(entity), entity,
                                  batch.Mesh.Pooled ? batch.MeshletBases[i] : 0u});
        }
    }

    auto& buffers = g_PlaneBuffers[GraphicsDevice::GetFrameIndex()][g_PlaneBufferIndex];
    if (!buffers.Upload)
    {
        const auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        const auto upload = CD3DX12_RESOURCE_DESC::Buffer(kPlaneRangeOffset + kPlaneBatchLimit * sizeof(PlaneBatchRange));
        if (FAILED(g_Device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &upload,
                                                      D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                      IID_PPV_ARGS(&buffers.Upload))))
        {
            return false;
        }
    }
    if (!buffers.Commands)
    {
        const auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto commands = CD3DX12_RESOURCE_DESC::Buffer(kPlaneCountOffset + kPlaneBatchLimit * sizeof(UINT),
                                                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(g_Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &commands,
                                                      D3D12FixBufferState(&defaultHeap, &commands, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT), nullptr,
                                                      IID_PPV_ARGS(&buffers.Commands))))
        {
            return false;
        }
    }
    UINT predicateCount = 0;
    const auto predicates = GpuObjectCulling::ReadPredicateView(commandList, cullView, predicateCount);
    if (!predicates)
    {
        return false;
    }
    void* mapped = nullptr;
    const D3D12_RANGE noRead{0, 0};
    if (FAILED(buffers.Upload->Map(0, &noRead, &mapped)))
    {
        return false;
    }
    memcpy(mapped, candidates.data(), candidates.size() * sizeof(PlaneCandidate));
    memcpy(static_cast<UINT8*>(mapped) + kPlaneRangeOffset, ranges.data(), ranges.size() * sizeof(PlaneBatchRange));
    buffers.Upload->Unmap(0, nullptr);
    ++g_PlaneBufferIndex;

    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(buffers.Commands.Get(),
        D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commandList->ResourceBarrier(1, &barrier);
    commandList->SetComputeRootSignature(g_PlaneCullRoot.Get());
    commandList->SetPipelineState(g_PlaneCullPso.Get());
    const auto uploadAddress = buffers.Upload->GetGPUVirtualAddress();
    commandList->SetComputeRootShaderResourceView(0, uploadAddress);
    commandList->SetComputeRootShaderResourceView(1, uploadAddress + kPlaneRangeOffset);
    commandList->SetComputeRootShaderResourceView(2, predicates);
    commandList->SetComputeRootUnorderedAccessView(3, buffers.Commands->GetGPUVirtualAddress());
    const UINT layout[]{kPlaneCountOffset, predicateCount};
    commandList->SetComputeRoot32BitConstants(4, _countof(layout), layout, 0);
    commandList->Dispatch(static_cast<UINT>(ranges.size()), 1, 1);
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commandList->ResourceBarrier(1, &barrier);

    ScenePasses::BeginModelPass(g_PlaneDrawRoot.Get());
    commandList->SetPipelineState(g_PlaneDrawPso.Get());
    const auto heap = FrameConstants::GetCbvHeap()->GetGPUDescriptorHandleForHeapStart();
    const UINT increment = FrameConstants::GetCbvIncrementSize();
    for (size_t index = 0; index < batches.size(); ++index)
    {
        const auto& batch = batches[index];
        const auto& range = ranges[index];
        MaterialBindings::SetMaterial(batch.Entities.front(), *batch.Material);
        TextureManager::TouchTexture(batch.TextureIndex);
        TextureManager::TouchTexture(batch.NormalIndex);
        commandList->SetGraphicsRootDescriptorTable(1, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, batch.TextureIndex, increment));
        commandList->SetGraphicsRootDescriptorTable(6, CD3DX12_GPU_DESCRIPTOR_HANDLE(heap, batch.NormalIndex, increment));
        BindMeshGeometry(commandList, batch.Mesh, {}, {});
        D3D12_RESOURCE_BARRIER vertices = CD3DX12_RESOURCE_BARRIER::Transition(batch.Mesh.Vertices, batch.Mesh.VertexState,
                                                              D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        commandList->ResourceBarrier(1, &vertices);
        commandList->ExecuteIndirect(g_PlaneCommandSignature.Get(), range.Count, buffers.Commands.Get(),
            UINT64(range.First) * kPlaneCommandStride, buffers.Commands.Get(), kPlaneCountOffset + index * sizeof(UINT));
        std::swap(vertices.Transition.StateBefore, vertices.Transition.StateAfter);
        commandList->ResourceBarrier(1, &vertices);
        ++g_Statistics.PlaneBatches;
        g_Statistics.BatchedPlaneChunks += range.Count;
    }
    ScenePasses::BeginModelPass();
    return true;
}

bool MeshShaderPipeline::Draw(ID3D12GraphicsCommandList* commandList, const StaticMeshData& mesh,
                              const XMFLOAT3& localCenter, const XMFLOAT3& localExtents)
{
    Geometry geometry;
    geometry.Vertices = mesh.VertexBuffer.Get();
    geometry.Indices = mesh.IndexBuffer.Get();
    geometry.VertexView = mesh.VertexBufferView;
    geometry.IndexView = mesh.IndexBufferView;
    geometry.ElementCount = mesh.IndexCount;
    return Draw(commandList, geometry, localCenter, localExtents);
}

bool MeshShaderPipeline::Draw(ID3D12GraphicsCommandList* commandList, const Geometry& geometry,
                              const XMFLOAT3& localCenter, const XMFLOAT3& localExtents)
{
    if (!commandList || !IsSupported() || !geometry.Vertices || geometry.ElementCount < 3 ||
        geometry.VertexView.StrideInBytes != 48 ||
        (geometry.Indices && geometry.IndexView.Format != DXGI_FORMAT_R16_UINT &&
         geometry.IndexView.Format != DXGI_FORMAT_R32_UINT))
    {
        return false;
    }
    ComPtr<ID3D12GraphicsCommandList6> meshCommandList;
    if (FAILED(commandList->QueryInterface(IID_PPV_ARGS(&meshCommandList))))
    {
        return false;
    }

    D3D12_RESOURCE_BARRIER barriers[2]{};
    UINT barrierCount = 0;
    const auto addBarrier = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
        D3D12_HEAP_PROPERTIES heap{};
        if (resource && SUCCEEDED(resource->GetHeapProperties(&heap, nullptr)) && heap.Type == D3D12_HEAP_TYPE_UPLOAD)
        {
            return;
        }
        if (resource && state != D3D12_RESOURCE_STATE_GENERIC_READ &&
            state != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)
        {
            barriers[barrierCount++] =
                CD3DX12_RESOURCE_BARRIER::Transition(resource, state, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }
    };
    addBarrier(geometry.Vertices, geometry.VertexState);
    addBarrier(geometry.Indices, geometry.IndexState);
    if (barrierCount > 0)
    {
        commandList->ResourceBarrier(barrierCount, barriers);
    }
    const bool visibilityPass = RendererSettings::GetComputeGBufferEnabled() && VisibilityBuffer::IsAvailable();
    commandList->SetPipelineState(visibilityPass ? g_PipelineState.Get() : g_GeometryPipelineState.Get());
    const bool cachedBounds = BindMeshGeometry(commandList, geometry, localCenter, localExtents);
    const UINT meshletCount = MeshDispatch::MeshletCount(geometry.ElementCount);
    // mesh nodes：メッシュレット数を渡すだけ（ページ分割なし。視錐台・Hi-Z の判定は振り分けノードが行う）。
    // 使えない・記録できなかったときは従来の AS/MS（DispatchMesh をページごとに発行）で描く
    const auto nodeVariant = visibilityPass ? VirtualGeometryMeshNodes::Variant::TerrainVisibility
                                            : VirtualGeometryMeshNodes::Variant::TerrainGeometry;
    bool nodesDispatched = false;
    if (meshletCount && VirtualGeometryMeshNodes::Ready(nodeVariant))
    {
        const UINT first = 0;
        commandList->SetGraphicsRoot32BitConstants(13, 1, &first, 15);
        // タイル単位のカリング（GPU のオブジェクトカリングの述語）もグラフの中で判定する。
        // 述語付き（SetPredication）の DispatchGraph はプレビュードライバーで GPU がハングしたため使わず、
        // 述語の値をルート 9（t0 space2。使う側が毎回設定するインスタンス用の枠）で渡して起動ノードが読む
        const D3D12_GPU_VIRTUAL_ADDRESS predicate = GpuObjectCulling::SuspendPredicationForShader(commandList);
        if (predicate)
        {
            commandList->SetGraphicsRootShaderResourceView(9, predicate);
        }
        nodesDispatched = VirtualGeometryMeshNodes::DispatchPipline(commandList, nodeVariant, meshletCount, true,
                                                                    predicate ? 1u : 0u);
        GpuObjectCulling::ResumePredication(commandList);
        if (nodesDispatched)
        {
            ++g_Statistics.Pages;
            g_Statistics.MaxGroupsPerPage = (max)(g_Statistics.MaxGroupsPerPage, meshletCount);
        }
    }
    for (UINT first = 0; !nodesDispatched && first < meshletCount;)
    {
        const UINT count = MeshDispatch::PageSize(meshletCount, first, g_PageLimit);
        commandList->SetPipelineState(visibilityPass ? g_PipelineState.Get() : g_GeometryPipelineState.Get());
        commandList->SetGraphicsRoot32BitConstants(13, 1, &first, 15);
        meshCommandList->DispatchMesh(count, 1, 1);
        ++g_Statistics.Pages;
        g_Statistics.MaxGroupsPerPage = (max)(g_Statistics.MaxGroupsPerPage, count);
        first += count;
    }
    ++g_Statistics.Draws;
    g_Statistics.Meshlets += meshletCount;
    if (cachedBounds)
    {
        g_Statistics.CachedBoundsMeshlets += meshletCount;
    }
    if (barrierCount > 0)
    {
        for (UINT index = 0; index < barrierCount; ++index)
        {
            swap(barriers[index].Transition.StateBefore, barriers[index].Transition.StateAfter);
        }
        commandList->ResourceBarrier(barrierCount, barriers);
    }
    return true;
}


