#include "pch.h"
#include "screenspaceeffects.h"
#include "rendererstate.h"
#include "renderersettings.h"
#include "camera.h"
#include "renderprofiler.h"
#include "graphicsdevice.h"
#include "dxccompiler.h"
#include "persistentpsocache.h"

constexpr D3D12_RESOURCE_STATES kShaderReadState =
    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

static ComPtr<ID3D12Device> g_Device;
static ComPtr<ID3D12DescriptorHeap> g_Heap;
// ClearUnorderedAccessViewFloat needs a second, non-shader-visible copy of the view.
static ComPtr<ID3D12DescriptorHeap> g_GiClearHeap;
static UINT g_DescriptorIncrement = 0;
static ComPtr<ID3D12RootSignature> g_RootSignature;
static ComPtr<ID3D12PipelineState> g_DeinterleavePso;
static ComPtr<ID3D12PipelineState> g_GeometryPso;
static ComPtr<ID3D12PipelineState> g_LightHistoryPso;
static ComPtr<ID3D12PipelineState> g_RayBinningPso;
static ComPtr<ID3D12PipelineState> g_SsgiDirectPso;
static ComPtr<ID3D12PipelineState> g_LocalTracePso;
static ComPtr<ID3D12PipelineState> g_IdentityTracePso;
static ComPtr<ID3D12PipelineState> g_SourceLocalPso;
static ComPtr<ID3D12PipelineState> g_SourceIdentityPso;
static ComPtr<ID3D12PipelineState> g_SsgiPso;
static ComPtr<ID3D12PipelineState> g_ResolvePso;
static ComPtr<ID3D12PipelineState> g_SsaoPso;
static ComPtr<ID3D12Resource> g_Ao;
static ComPtr<ID3D12Resource> g_Gi;
static ComPtr<ID3D12Resource> g_History;
static ComPtr<ID3D12Resource> g_DeDepth;
static ComPtr<ID3D12Resource> g_DeNormal;
static ComPtr<ID3D12Resource> g_DeLight;
static ComPtr<ID3D12Resource> g_DeGi;
static ComPtr<ID3D12Resource> g_RayOrder;
static ComPtr<ID3D12Resource> g_Constants;
UINT8* g_MappedConstants = nullptr;
static UINT g_Width = 0;
static UINT g_Height = 0;
static UINT g_DeWidth = 0;
static UINT g_DeHeight = 0;
static bool g_TiledRayOrder = false;
static bool g_SizeReady = false;
DXGI_FORMAT g_LightingFormat = DXGI_FORMAT_UNKNOWN;
static bool g_HistoryValid = false;
static bool g_RayOrderInitialized = false;

// One 64-lane group per 8x8 tile. The previous flat dispatch exceeds the
// D3D12 per-axis limit starting at 2048x2048. New shaders also accept a flat
// dispatch, so a mixed installation can safely use the older layout.
struct RayOrderDispatch
{
    UINT X = 0;
    UINT Y = 0;
};

static RayOrderDispatch g_RayGroups;

static RayOrderDispatch RayOrderGroups(UINT width, UINT height, bool tiled)
{
    if (!width || !height || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
        height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
    {
        return {};
    }
    const UINT x = (width + 7u) / 8u;
    const UINT y = (height + 7u) / 8u;
    if (tiled)
    {
        return {x, y};
    }
    if (x * y > D3D12_CS_DISPATCH_MAX_THREAD_GROUPS_PER_DIMENSION)
    {
        return {};
    }
    return {x * y, 1};
}

struct alignas(16) Constants
{
    XMFLOAT4X4 InvViewProjection{};
    XMUINT2 FullExtent{};
    XMUINT2 DeinterleavedExtent{};
    XMFLOAT4 EffectParams{};
    XMUINT4 FeatureFlags{};
};

constexpr UINT kConstantStride = (sizeof(Constants) + 255u) & ~255u;

static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index)
{
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_Heap->GetCPUDescriptorHandleForHeapStart(), index, g_DescriptorIncrement);
}

static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index)
{
    return CD3DX12_GPU_DESCRIPTOR_HANDLE(g_Heap->GetGPUDescriptorHandleForHeapStart(), index, g_DescriptorIncrement);
}

static bool CreateScreenPipeline(ID3DBlob* shader, ComPtr<ID3D12PipelineState>& output)
{
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_RootSignature.Get();
    desc.CS = CD3DX12_SHADER_BYTECODE(shader);
    return SUCCEEDED(PersistentPsoCache::Compute(g_Device.Get(), desc, output));
}

static bool LoadPipeline(const wchar_t* path, ComPtr<ID3D12PipelineState>& output, bool optional = false)
{
    ComPtr<ID3DBlob> shader;
    if (FAILED(D3DReadFileToBlob(path, &shader)))
    {
        if (!optional)
        {
            Debug::Log("Screen-space shader is missing: %ls\n", path);
        }
        return false;
    }
    return CreateScreenPipeline(shader.Get(), output);
}

static bool LoadRayOrderPipeline(const wchar_t* source, const wchar_t* tiledBlob, const wchar_t* legacyBlob,
                                 bool trySm610, ComPtr<ID3D12PipelineState>& output)
{
    // Require the new entry by name. An older source file must never produce a
    // PSO that gets dispatched in 2D but only consumes the X coordinate.
    auto compile = [&](bool sm610) {
        ComPtr<ID3DBlob> shader, errors;
        const D3D_SHADER_MACRO defines[] = {{"RP_TILED_DISPATCH", "1"}, {"USE_SM610", "1"}, {}};
        const D3D_SHADER_MACRO baseline[] = {{"RP_TILED_DISPATCH", "1"}, {}};
        return SUCCEEDED(DxcCompileFromFileCompat(source, sm610 ? defines : baseline,
                                                  D3D_COMPILE_STANDARD_FILE_INCLUDE, "main2D",
                                                  sm610 ? "cs_6_10" : "cs_6_0", D3DCOMPILE_OPTIMIZATION_LEVEL3,
                                                  0, &shader, &errors)) &&
               shader && CreateScreenPipeline(shader.Get(), output);
    };
    if ((trySm610 && compile(true)) || LoadPipeline(tiledBlob, output, true) || compile(false))
    {
        return true;
    }
    g_TiledRayOrder = false;
    Debug::Log("Screen-space shader: falling back to legacy 1D dispatch for %ls\n", legacyBlob);
    return LoadPipeline(legacyBlob, output);
}

bool CreateTexture(UINT width, UINT height, UINT16 arraySize, DXGI_FORMAT format, ComPtr<ID3D12Resource>& resource,
                   UINT srvIndex, UINT uavIndex)
{
    auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    auto desc = CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, arraySize, 1, 1, 0,
                                             D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, kShaderReadState), nullptr,
                                                 IID_PPV_ARGS(&resource))))
    {
        return false;
    }

    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = format;
    if (arraySize > 1)
    {
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    }
    else
    {
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    }
    if (arraySize > 1)
    {
        srv.Texture2DArray.MipLevels = 1;
        srv.Texture2DArray.ArraySize = arraySize;
    }
    else
    {
        srv.Texture2D.MipLevels = 1;
    }
    g_Device->CreateShaderResourceView(resource.Get(), &srv, Cpu(srvIndex));

    D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
    uav.Format = format;
    if (arraySize > 1)
    {
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
    }
    else
    {
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    }
    if (arraySize > 1)
    {
        uav.Texture2DArray.ArraySize = arraySize;
    }
    g_Device->CreateUnorderedAccessView(resource.Get(), nullptr, &uav, Cpu(uavIndex));
    if (g_GiClearHeap && uavIndex == RendererState::g_kSSGI_UAV_INDEX)
    {
        g_Device->CreateUnorderedAccessView(resource.Get(), nullptr, &uav,
                                             g_GiClearHeap->GetCPUDescriptorHandleForHeapStart());
    }
    return true;
}

void BindCommon(ID3D12GraphicsCommandList* commandList, D3D12_GPU_DESCRIPTOR_HANDLE t0, D3D12_GPU_DESCRIPTOR_HANDLE t1,
                D3D12_GPU_DESCRIPTOR_HANDLE t2, D3D12_GPU_DESCRIPTOR_HANDLE t3, D3D12_GPU_DESCRIPTOR_HANDLE u0,
                D3D12_GPU_DESCRIPTOR_HANDLE u1, D3D12_GPU_DESCRIPTOR_HANDLE u2, D3D12_GPU_DESCRIPTOR_HANDLE u3,
                UINT frameIndex)
{
    commandList->SetComputeRootDescriptorTable(0, t0);
    commandList->SetComputeRootDescriptorTable(1, t1);
    commandList->SetComputeRootDescriptorTable(2, t2);
    commandList->SetComputeRootDescriptorTable(3, t3);
    commandList->SetComputeRootDescriptorTable(4, u0);
    commandList->SetComputeRootDescriptorTable(5, u1);
    commandList->SetComputeRootDescriptorTable(6, u2);
    commandList->SetComputeRootDescriptorTable(7, u3);
    commandList->SetComputeRootConstantBufferView(8,
                                                  g_Constants->GetGPUVirtualAddress() + frameIndex * kConstantStride);
}

void Transition(ID3D12GraphicsCommandList* commandList, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                D3D12_RESOURCE_STATES after)
{
    if (!resource || before == after)
    {
        return;
    }
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
    commandList->ResourceBarrier(1, &barrier);
}

static bool LoadSsgiPipeline()
{
    // A distinct blob is required: the legacy UAV is a 16-slice array, not
    // the full-resolution texture. Keep legacy shaders working in old builds.
    ComPtr<ID3D12PipelineState> direct;
    if (LoadPipeline(L"shader/hlsl/build/SsgiDirectCS.2d.cso", direct, true))
    {
        g_SsgiDirectPso = std::move(direct);
        return true;
    }
    return LoadRayOrderPipeline(L"shader/hlsl/SsgiDeinterleavedCS.hlsl", L"shader/hlsl/build/SsgiDeinterleavedCS.2d.cso",
                                L"shader/hlsl/build/SsgiDeinterleavedCS.cso", false, g_SsgiPso) &&
           LoadPipeline(L"shader/hlsl/build/SsgiResolveCS.cso", g_ResolvePso);
}

bool ScreenSpaceEffects::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT descriptorIncrement)
{
    Shutdown();
    if (!device || !heap || descriptorIncrement == 0)
    {
        return false;
    }
    g_Device = device;
    g_Heap = heap;
    g_DescriptorIncrement = descriptorIncrement;

    D3D12_DESCRIPTOR_HEAP_DESC clearHeap{};
    clearHeap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    clearHeap.NumDescriptors = 1;
    clearHeap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
    // An optional fast path: failure must not disable SSGI or SSAO.
    if (FAILED(device->CreateDescriptorHeap(&clearHeap, IID_PPV_ARGS(&g_GiClearHeap))))
    {
        g_GiClearHeap.Reset();
    }

    CD3DX12_DESCRIPTOR_RANGE ranges[8];
    for (UINT i = 0; i < 4; ++i)
    {
        ranges[i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, i);
    }
    for (UINT i = 0; i < 4; ++i)
    {
        ranges[4 + i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, i);
    }
    CD3DX12_ROOT_PARAMETER parameters[9];
    for (UINT i = 0; i < 8; ++i)
    {
        parameters[i].InitAsDescriptorTable(1, &ranges[i]);
    }
    parameters[8].InitAsConstantBufferView(0);
    CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
    CD3DX12_ROOT_SIGNATURE_DESC rootDesc(_countof(parameters), parameters, 1, &sampler, D3D12_ROOT_SIGNATURE_FLAG_NONE);
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeRootSignature(&rootDesc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)))
    {
        if (errors)
        {
            Debug::Log("Screen-space root signature: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
        }
        return false;
    }
    if (FAILED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&g_RootSignature))))
    {
        return false;
    }

    g_TiledRayOrder = true;
    const bool pipelinesReady =
        LoadPipeline(L"shader/hlsl/build/ScreenSpaceDeinterleaveCS.cso", g_DeinterleavePso) &&
        LoadRayOrderPipeline(L"shader/hlsl/RayBinningCS.hlsl", L"shader/hlsl/build/RayBinningCS.2d.cso",
                             L"shader/hlsl/build/RayBinningCS.cso", GraphicsDevice::GetFeatureCapabilities().ShaderModel610,
                             g_RayBinningPso) &&
        LoadSsgiPipeline() &&
        LoadPipeline(L"shader/hlsl/build/SsaoVisibilityBitmaskCS.cso", g_SsaoPso);
    if (!pipelinesReady)
    {
        return false;
    }

    // This entry uses one 8x8 tile per 2D group, with a full-resolution output.
    // Old, partially upgraded, and rejected packages retain their original paths.
    if (g_TiledRayOrder && g_SsgiDirectPso)
    {
        if (!LoadPipeline(L"shader/hlsl/build/SsgiLocalTraceCS.cso", g_LocalTracePso, true) ||
            !LoadPipeline(L"shader/hlsl/build/SsgiIdentityTraceCS.cso", g_IdentityTracePso, true))
        {
            g_LocalTracePso.Reset();
            g_IdentityTracePso.Reset();
        }
    }

    if (g_LocalTracePso &&
        (!LoadPipeline(L"shader/hlsl/build/SsgiSourceLocalCS.cso", g_SourceLocalPso, true) ||
         !LoadPipeline(L"shader/hlsl/build/SsgiSourceIdentityCS.cso", g_SourceIdentityPso, true)))
    {
        g_SourceLocalPso.Reset();
        g_SourceIdentityPso.Reset();
    }

    // Older installations can lack either shader. Select the two as a pair;
    // the legacy path still owns its full-resolution CopyResource history.
    if (!LoadPipeline(L"shader/hlsl/build/ScreenSpaceGeometryCS.cso", g_GeometryPso, true) ||
        !LoadPipeline(L"shader/hlsl/build/ScreenSpaceLightHistoryCS.cso", g_LightHistoryPso, true))
    {
        g_GeometryPso.Reset();
        g_LightHistoryPso.Reset();
    }

    auto uploadHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    auto constantDesc = CD3DX12_RESOURCE_DESC::Buffer(kConstantStride * RendererState::g_kFRAME_COUNT);
    if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &constantDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g_Constants))))
    {
        return false;
    }
    CD3DX12_RANGE readRange(0, 0);
    return SUCCEEDED(g_Constants->Map(0, &readRange, reinterpret_cast<void**>(&g_MappedConstants)));
}

void ScreenSpaceEffects::Shutdown()
{
    if (g_Constants && g_MappedConstants)
    {
        g_Constants->Unmap(0, nullptr);
    }
    g_MappedConstants = nullptr;
    g_Constants.Reset();
    g_RayOrder.Reset();
    g_DeGi.Reset();
    g_DeLight.Reset();
    g_DeNormal.Reset();
    g_DeDepth.Reset();
    g_History.Reset();
    g_Gi.Reset();
    g_Ao.Reset();
    g_SsaoPso.Reset();
    g_ResolvePso.Reset();
    g_SsgiPso.Reset();
    g_SsgiDirectPso.Reset();
    g_LocalTracePso.Reset();
    g_IdentityTracePso.Reset();
    g_SourceLocalPso.Reset();
    g_SourceIdentityPso.Reset();
    g_RayBinningPso.Reset();
    g_DeinterleavePso.Reset();
    g_GeometryPso.Reset();
    g_LightHistoryPso.Reset();
    g_RootSignature.Reset();
    g_GiClearHeap.Reset();
    g_Heap.Reset();
    g_Device.Reset();
    g_Width = g_Height = g_DeWidth = g_DeHeight = 0;
    g_TiledRayOrder = g_SizeReady = false;
    g_RayGroups = {};
    g_LightingFormat = DXGI_FORMAT_UNKNOWN;
    g_HistoryValid = false;
    g_RayOrderInitialized = false;
    g_DescriptorIncrement = 0;
}

bool ScreenSpaceEffects::Resize(UINT width, UINT height, DXGI_FORMAT lightingFormat)
{
    if (!g_Device || !g_Heap || !RayOrderGroups(width, height, true).X)
    {
        g_SizeReady = false;
        return false;
    }
    if (g_SizeReady && g_Width == width && g_Height == height && g_LightingFormat == lightingFormat)
    {
        return true;
    }
    g_SizeReady = false;
    g_Width = width;
    g_Height = height;
    g_DeWidth = (width + 3u) / 4u;
    g_DeHeight = (height + 3u) / 4u;
    g_LightingFormat = lightingFormat;
    g_HistoryValid = false;
    g_RayOrderInitialized = false;
    g_RayGroups = RayOrderGroups(width, height, g_TiledRayOrder);

    if (!CreateTexture(width, height, 1, DXGI_FORMAT_R16_FLOAT, g_Ao, RendererState::g_kSSAO_SRV_INDEX,
                       RendererState::g_kSSAO_UAV_INDEX) ||
        !CreateTexture(width, height, 1, lightingFormat, g_Gi, RendererState::g_kSSGI_SRV_INDEX,
                       RendererState::g_kSSGI_UAV_INDEX) ||
        !CreateTexture(g_DeWidth, g_DeHeight, 16, DXGI_FORMAT_R32_FLOAT, g_DeDepth,
                       RendererState::g_kSS_DEINTERLEAVED_DEPTH_SRV_INDEX,
                       RendererState::g_kSS_DEINTERLEAVED_DEPTH_UAV_INDEX) ||
        !CreateTexture(g_DeWidth, g_DeHeight, 16, DXGI_FORMAT_R16G16B16A16_FLOAT, g_DeNormal,
                       RendererState::g_kSS_DEINTERLEAVED_NORMAL_SRV_INDEX,
                       RendererState::g_kSS_DEINTERLEAVED_NORMAL_UAV_INDEX) ||
        !CreateTexture(g_DeWidth, g_DeHeight, 16, lightingFormat, g_DeLight,
                       RendererState::g_kSS_DEINTERLEAVED_LIGHT_SRV_INDEX,
                       RendererState::g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX))
    {
        return false;
    }

    if (g_SsgiDirectPso)
    {
        // Slots retained for BindCommon; no resource is needed for the unused
        // array. Recreate the descriptors on every format/size change.
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Format = lightingFormat;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Texture2DArray.MipLevels = 1;
        srv.Texture2DArray.ArraySize = 16;
        g_Device->CreateShaderResourceView(nullptr, &srv, Cpu(RendererState::g_kSS_DEINTERLEAVED_GI_SRV_INDEX));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = lightingFormat;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2DARRAY;
        uav.Texture2DArray.ArraySize = 16;
        g_Device->CreateUnorderedAccessView(nullptr, nullptr, &uav, Cpu(RendererState::g_kSS_DEINTERLEAVED_GI_UAV_INDEX));
    }
    else if (!CreateTexture(g_DeWidth, g_DeHeight, 16, lightingFormat, g_DeGi,
                            RendererState::g_kSS_DEINTERLEAVED_GI_SRV_INDEX,
                            RendererState::g_kSS_DEINTERLEAVED_GI_UAV_INDEX))
    {
        return false;
    }

    auto defaultHeap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);

    if (!g_LightHistoryPso)
    {
        auto historyDesc =
            CD3DX12_RESOURCE_DESC::Tex2D(lightingFormat, width, height, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_NONE);
        if (FAILED(g_Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &historyDesc, D3D12FixBufferState(&defaultHeap, &historyDesc, kShaderReadState),
                                                     nullptr, IID_PPV_ARGS(&g_History))))
        {
            return false;
        }
        g_History->SetName(L"SSGI Previous Lighting History");
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC historySrv{};
    historySrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    historySrv.Format = lightingFormat;
    historySrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    historySrv.Texture2D.MipLevels = 1;
    // Without a legacy history resource this is a typed null SRV for
    // unused bindings and the original first-frame black-history shader.
    g_Device->CreateShaderResourceView(g_History.Get(), &historySrv, Cpu(RendererState::g_kSS_HISTORY_SRV_INDEX));

    if (!g_RayGroups.X)
    {
        // Legacy-only package at high resolution: keep SSAO, return black GI
        // instead of reading an unwritten texture or issuing an invalid Dispatch.
        Debug::Log("SSGI disabled at %ux%u: rebuild the tiled screen-space shaders.\n", width, height);
        g_Device->CreateShaderResourceView(nullptr, &historySrv, Cpu(RendererState::g_kSSGI_SRV_INDEX));
        g_RayOrder.Reset();
        g_SizeReady = true;
        return true;
    }
    const UINT rayCount = g_RayGroups.X * g_RayGroups.Y * 64u;
    auto rayDesc = CD3DX12_RESOURCE_DESC::Buffer(static_cast<UINT64>(rayCount) * sizeof(uint32_t),
                                                 D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    // The local trace does not bind the ordering buffer. Supply typed null
    // views to keep the common descriptor layout stable.
    g_RayOrder.Reset();
    if (!g_LocalTracePso &&
        FAILED(g_Device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &rayDesc,
                                                 D3D12_RESOURCE_STATE_COMMON, nullptr, IID_PPV_ARGS(&g_RayOrder))))
    {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC raySrv{};
    raySrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    raySrv.Format = DXGI_FORMAT_UNKNOWN;
    raySrv.ViewDimension = D3D12_SRV_DIMENSION_BUFFER;
    raySrv.Buffer.NumElements = rayCount;
    raySrv.Buffer.StructureByteStride = sizeof(uint32_t);
    g_Device->CreateShaderResourceView(g_RayOrder.Get(), &raySrv, Cpu(RendererState::g_kSS_RAY_ORDER_SRV_INDEX));
    D3D12_UNORDERED_ACCESS_VIEW_DESC rayUav{};
    rayUav.Format = DXGI_FORMAT_UNKNOWN;
    rayUav.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
    rayUav.Buffer.NumElements = rayCount;
    rayUav.Buffer.StructureByteStride = sizeof(uint32_t);
    g_Device->CreateUnorderedAccessView(g_RayOrder.Get(), nullptr, &rayUav,
                                        Cpu(RendererState::g_kSS_RAY_ORDER_UAV_INDEX));
    g_SizeReady = true;
    return true;
}

bool ScreenSpaceEffects::IsAvailable()
{
    return g_SizeReady && g_MappedConstants && g_RootSignature && g_DeinterleavePso && g_RayBinningPso &&
           (g_SsgiDirectPso || (g_SsgiPso && g_ResolvePso && g_DeGi)) && g_SsaoPso && g_Ao && g_Gi &&
           (g_LightHistoryPso || g_History);
}

static bool MatchesSsgiGeometryView(const D3D12_RESOURCE_DESC& resource, DXGI_FORMAT format, UINT width, UINT height)
{
    return resource.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && resource.Format == format &&
           resource.Width == width && resource.Height == height && resource.DepthOrArraySize == 1 &&
           resource.MipLevels == 1 && resource.SampleDesc.Count == 1;
}

// Both the direct trace and legacy array+resolve produce opaque black at zero
// strength. With no previous lighting, every history tap is zero as well.
static bool SsgiHasOnlyBlackOutput(float strength, bool validHistory)
{
    return strength == 0.0f || (!validHistory && strength >= 0.0f && std::isfinite(strength));
}

static void ClearSsgiOutput(ID3D12GraphicsCommandList* commandList)
{
    constexpr float opaqueBlack[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    ID3D12DescriptorHeap* heaps[] = {g_Heap.Get()};
    commandList->SetDescriptorHeaps(1, heaps);
    Transition(commandList, g_Gi.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    commandList->ClearUnorderedAccessViewFloat(Gpu(RendererState::g_kSSGI_UAV_INDEX),
                                               g_GiClearHeap->GetCPUDescriptorHandleForHeapStart(), g_Gi.Get(),
                                               opaqueBlack, 0, nullptr);
    Transition(commandList, g_Gi.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
}

void ScreenSpaceEffects::Execute(ID3D12GraphicsCommandList* commandList, ID3D12Resource* depth, ID3D12Resource* normal,
                                 D3D12_GPU_DESCRIPTOR_HANDLE depthSrv, D3D12_GPU_DESCRIPTOR_HANDLE normalSrv,
                                 UINT frameIndex)
{
    if (!commandList || !depth || !normal || !IsAvailable())
    {
        return;
    }
    const bool runAo = RendererSettings::GetSsaoEnabled();
    const bool runGi = g_RayGroups.X && RendererSettings::GetSsgiEnabled();
    const float giStrength = RendererSettings::GetSsgiIntensity();
    const bool clearGi = runGi && g_GiClearHeap && SsgiHasOnlyBlackOutput(giStrength, g_HistoryValid);
    if (clearGi)
    {
        RenderProfiler::ScopedEvent profile("SSGI Opaque Black", commandList);
        ClearSsgiOutput(commandList);
    }
    if (!runAo && (!runGi || clearGi))
    {
        return;
    }
    frameIndex %= RendererState::g_kFRAME_COUNT;
    Constants constants{};
    XMMATRIX view = XMMatrixIdentity();
    XMMATRIX projection = XMMatrixIdentity();
    Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
    XMStoreFloat4x4(&constants.InvViewProjection, XMMatrixTranspose(XMMatrixInverse(nullptr, view * projection)));
    constants.FullExtent = XMUINT2(g_Width, g_Height);
    constants.DeinterleavedExtent = XMUINT2(g_DeWidth, g_DeHeight);
    constants.EffectParams = XMFLOAT4(RendererSettings::GetSsaoRadius(), RendererSettings::GetSsaoPower(),
                                      giStrength, static_cast<float>(g_HistoryValid));
    constants.FeatureFlags = XMUINT4(static_cast<UINT>(RendererSettings::GetRayBinningEnabled()), 0u, 0u, 0u);
    memcpy(g_MappedConstants + frameIndex * kConstantStride, &constants, sizeof(constants));

    ID3D12DescriptorHeap* heaps[] = {g_Heap.Get()};
    commandList->SetDescriptorHeaps(1, heaps);
    commandList->SetComputeRootSignature(g_RootSignature.Get());
    Transition(commandList, depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kShaderReadState);
    Transition(commandList, normal, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kShaderReadState);

    const auto deDepthSrv = Gpu(RendererState::g_kSS_DEINTERLEAVED_DEPTH_SRV_INDEX);
    const auto deNormalSrv = Gpu(RendererState::g_kSS_DEINTERLEAVED_NORMAL_SRV_INDEX);
    const auto deLightSrv = Gpu(RendererState::g_kSS_DEINTERLEAVED_LIGHT_SRV_INDEX);
    const auto deGiSrv = Gpu(RendererState::g_kSS_DEINTERLEAVED_GI_SRV_INDEX);
    const auto raySrv = Gpu(RendererState::g_kSS_RAY_ORDER_SRV_INDEX);
    const auto deDepthUav = Gpu(RendererState::g_kSS_DEINTERLEAVED_DEPTH_UAV_INDEX);
    const auto deNormalUav = Gpu(RendererState::g_kSS_DEINTERLEAVED_NORMAL_UAV_INDEX);
    const auto deLightUav = Gpu(RendererState::g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX);
    const auto deGiUav = Gpu(RendererState::g_kSS_DEINTERLEAVED_GI_UAV_INDEX);

    if (runAo)
    {
        RenderProfiler::ScopedEvent profile("SSAO Visibility Bitmask", commandList);
        Transition(commandList, g_Ao.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commandList->SetPipelineState(g_SsaoPso.Get());
        BindCommon(commandList, depthSrv, normalSrv, GetFallbackSrv(), GetFallbackSrv(),
                   Gpu(RendererState::g_kSSAO_UAV_INDEX), deNormalUav, deLightUav, deGiUav, frameIndex);
        commandList->Dispatch((g_Width + 7u) / 8u, (g_Height + 7u) / 8u, 1);
        Transition(commandList, g_Ao.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
    }

    // Only substitute the exact GBuffer values that the current geometry pass
    // would copy. Keep the original full/geometry PSOs for mismatched resources,
    // invalid history, and old or partial shader packages.
    const bool directSources = runGi && !clearGi && g_SourceLocalPso && g_LightHistoryPso && g_HistoryValid &&
        depthSrv.ptr && normalSrv.ptr &&
        MatchesSsgiGeometryView(depth->GetDesc(), DXGI_FORMAT_R32_FLOAT, g_Width, g_Height) &&
        MatchesSsgiGeometryView(normal->GetDesc(), DXGI_FORMAT_R16G16B16A16_FLOAT, g_Width, g_Height);
    if (directSources)
    {
        RenderProfiler::ScopedEvent profile("SSGI Direct GBuffer + Ray Binning", commandList);
        Transition(commandList, g_Gi.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commandList->SetPipelineState(constants.FeatureFlags.x ? g_SourceLocalPso.Get() : g_SourceIdentityPso.Get());
        BindCommon(commandList, depthSrv, normalSrv, deLightSrv, raySrv, Gpu(RendererState::g_kSSGI_UAV_INDEX),
                   deNormalUav, deLightUav, deGiUav, frameIndex);
        commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1);
        Transition(commandList, g_Gi.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
    }
    else if (runGi && !clearGi)
    {
        RenderProfiler::ScopedEvent profile("SSGI Deinterleaved + Ray Binning", commandList);
        Transition(commandList, g_DeDepth.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        Transition(commandList, g_DeNormal.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        // After an in-place capture the light array is already ready to read.
        // On the first frame or after an invalidation, write zeros as before.
        const bool keepCapturedLight = g_HistoryValid && g_GeometryPso;
        if (!keepCapturedLight)
        {
            Transition(commandList, g_DeLight.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        commandList->SetPipelineState(keepCapturedLight ? g_GeometryPso.Get() : g_DeinterleavePso.Get());
        BindCommon(commandList, depthSrv, normalSrv, Gpu(RendererState::g_kSS_HISTORY_SRV_INDEX), GetFallbackSrv(),
                   deDepthUav, deNormalUav, deLightUav, deGiUav, frameIndex);
        commandList->Dispatch((g_DeWidth + 7u) / 8u, (g_DeHeight + 7u) / 8u, 16);
        Transition(commandList, g_DeDepth.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        Transition(commandList, g_DeNormal.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        if (!keepCapturedLight)
        {
            Transition(commandList, g_DeLight.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        }

        D3D12_RESOURCE_STATES previousState;
        if (!g_LocalTracePso)
        {
            if (g_RayOrderInitialized)
            {
                previousState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            else
            {
                previousState = D3D12_RESOURCE_STATE_COMMON;
            }
            Transition(commandList, g_RayOrder.Get(), previousState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            g_RayOrderInitialized = true;
            commandList->SetPipelineState(g_RayBinningPso.Get());
            BindCommon(commandList, deDepthSrv, deNormalSrv, deLightSrv, deGiSrv,
                       Gpu(RendererState::g_kSS_RAY_ORDER_UAV_INDEX), deNormalUav, deLightUav, deGiUav, frameIndex);
            commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1);
            Transition(commandList, g_RayOrder.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                       D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        }

        const auto giUav = Gpu(RendererState::g_kSSGI_UAV_INDEX);
        if (g_SsgiDirectPso)
        {
            Transition(commandList, g_Gi.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            auto tracePso = g_SsgiDirectPso.Get();
            if (g_LocalTracePso)
            {
                tracePso = constants.FeatureFlags.x ? g_LocalTracePso.Get() : g_IdentityTracePso.Get();
            }
            commandList->SetPipelineState(tracePso);
            BindCommon(commandList, deDepthSrv, deNormalSrv, deLightSrv, raySrv, giUav, deNormalUav, deLightUav,
                       deGiUav, frameIndex);
            commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1);
            Transition(commandList, g_Gi.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        }
        else
        {
            Transition(commandList, g_DeGi.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commandList->SetPipelineState(g_SsgiPso.Get());
            BindCommon(commandList, deDepthSrv, deNormalSrv, deLightSrv, raySrv, deGiUav, deNormalUav, deLightUav,
                       deDepthUav, frameIndex);
            commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1);
            Transition(commandList, g_DeGi.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);

            Transition(commandList, g_Gi.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commandList->SetPipelineState(g_ResolvePso.Get());
            BindCommon(commandList, deGiSrv, deNormalSrv, deLightSrv, raySrv, giUav, deNormalUav, deLightUav,
                       deDepthUav, frameIndex);
            commandList->Dispatch((g_Width + 7u) / 8u, (g_Height + 7u) / 8u, 1);
            Transition(commandList, g_Gi.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        }
    }

    Transition(commandList, depth, kShaderReadState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    Transition(commandList, normal, kShaderReadState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void ScreenSpaceEffects::CaptureHistory(ID3D12GraphicsCommandList* commandList, ID3D12Resource* lighting,
                                        D3D12_GPU_DESCRIPTOR_HANDLE lightingSrv)
{
    if (!g_SizeReady || !g_RayGroups.X || !RendererSettings::GetSsgiEnabled())
    {
        g_HistoryValid = false;
        return;
    }
    if (!commandList || !lighting)
    {
        return;
    }
    if (g_LightHistoryPso)
    {
        if (!lightingSrv.ptr)
        {
            g_HistoryValid = false;
            return;
        }
        ID3D12DescriptorHeap* heaps[] = {g_Heap.Get()};
        commandList->SetDescriptorHeaps(1, heaps);
        commandList->SetComputeRootSignature(g_RootSignature.Get());
        Transition(commandList, lighting, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kShaderReadState);
        Transition(commandList, g_DeLight.Get(), kShaderReadState, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commandList->SetPipelineState(g_LightHistoryPso.Get());
        commandList->SetComputeRootDescriptorTable(0, lightingSrv);
        commandList->SetComputeRootDescriptorTable(6, Gpu(RendererState::g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX));
        commandList->Dispatch((g_DeWidth + 7u) / 8u, (g_DeHeight + 7u) / 8u, 16);
        Transition(commandList, g_DeLight.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kShaderReadState);
        Transition(commandList, lighting, kShaderReadState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        g_HistoryValid = true;
        return;
    }
    if (!g_History)
    {
        return;
    }
    Transition(commandList, lighting, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Transition(commandList, g_History.Get(), kShaderReadState, D3D12_RESOURCE_STATE_COPY_DEST);
    commandList->CopyResource(g_History.Get(), lighting);
    Transition(commandList, g_History.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kShaderReadState);
    Transition(commandList, lighting, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    g_HistoryValid = true;
}

D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetAoSrv()
{
    return Gpu(RendererState::g_kSSAO_SRV_INDEX);
}

D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetGiSrv()
{
    return Gpu(RendererState::g_kSSGI_SRV_INDEX);
}

D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetFallbackSrv()
{
    return Gpu(RendererState::g_kSS_HISTORY_SRV_INDEX);
}

