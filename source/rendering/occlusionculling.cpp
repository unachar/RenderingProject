#include "pch.h"
#include "occlusionculling.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "graphicsdevice.h"
#include "renderersettings.h"
#include "rendererstate.h"
#include "rendergraph.h"
#include "renderprofiler.h"
#include "meshshaderpipeline.h"
#include "proceduralscene.h"
#include "virtualgeometry/virtualgeometrytraversal.h"
#include "persistentpsocache.h"

static ComPtr<ID3D12Device> g_Device;
static ComPtr<ID3D12DescriptorHeap> g_Heap;
static UINT g_Increment = 0;
static ComPtr<ID3D12RootSignature> g_RootSignature;
static ComPtr<ID3D12PipelineState> g_ReducePso, g_CopyPso, g_DebugPso;
static ComPtr<ID3D12Resource> g_DebugTexture;
static UINT g_DebugMip = 0;
static bool g_DebugEnabled = false, g_DebugReady = false;
static ComPtr<ID3D12Resource> g_OccluderDepth;
static ComPtr<ID3D12DescriptorHeap> g_OccluderDsv;
static ComPtr<ID3D12Resource> g_HiZ[2];
static UINT g_Width = 0;
static UINT g_Height = 0;
static UINT g_MipCount = 0;
static UINT g_PreviousIndex = 0;
static UINT g_CurrentIndex = 1;
static UINT g_Phase = 0;
static bool g_PreviousValid = false;
static bool g_CurrentValid = false;

static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index)
{
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_Heap->GetCPUDescriptorHandleForHeapStart(), index, g_Increment);
}

static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index)
{
    return CD3DX12_GPU_DESCRIPTOR_HANDLE(g_Heap->GetGPUDescriptorHandleForHeapStart(), index, g_Increment);
}

static bool LoadPipeline(const wchar_t* path, ComPtr<ID3D12PipelineState>& output)
{
    ComPtr<ID3DBlob> shader;
    if (FAILED(D3DReadFileToBlob(path, &shader)))
    {
        return false;
    }
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.pRootSignature = g_RootSignature.Get();
    desc.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
    return SUCCEEDED(PersistentPsoCache::Compute(g_Device.Get(), desc, output));
}

bool OcclusionCulling::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT descriptorIncrement)
{
    Shutdown();
    if (!device || !heap || descriptorIncrement == 0)
    {
        return false;
    }
    g_Device = device;
    g_Heap = heap;
    g_Increment = descriptorIncrement;
    CD3DX12_DESCRIPTOR_RANGE ranges[5];
    ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
    ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 1);
    ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 2);
    ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 3);
    CD3DX12_ROOT_PARAMETER parameters[6];
    parameters[0].InitAsDescriptorTable(1, &ranges[0]);
    parameters[1].InitAsDescriptorTable(1, &ranges[1]);
    parameters[2].InitAsConstants(8, 0);
    parameters[3].InitAsDescriptorTable(1, &ranges[2]);
    parameters[4].InitAsDescriptorTable(1, &ranges[3]);
    parameters[5].InitAsDescriptorTable(1, &ranges[4]);
    CD3DX12_ROOT_SIGNATURE_DESC desc(_countof(parameters), parameters, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE);
    ComPtr<ID3DBlob> serialized;
    ComPtr<ID3DBlob> errors;
    if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)))
    {
        if (errors)
        {
            Debug::Log("Hi-Z root signature: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
        }
        return false;
    }
    if (FAILED(PersistentPsoCache::CreateRootSignature(device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                           IID_PPV_ARGS(&g_RootSignature))))
    {
        return false;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC nullSrv{};
    nullSrv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    nullSrv.Format = DXGI_FORMAT_R32_FLOAT;
    nullSrv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nullSrv.Texture2D.MipLevels = 1;
    for (UINT i = 0; i < 2; ++i)
    {
        device->CreateShaderResourceView(nullptr, &nullSrv, Cpu(RendererState::g_kHIZ_SRV_START_INDEX + i));
    }
    return LoadPipeline(L"shader/hlsl/build/HiZReduceCS.cso", g_ReducePso) &&
           LoadPipeline(L"shader/hlsl/build/HiZCopyCS.cso", g_CopyPso) &&
           LoadPipeline(L"shader/hlsl/build/HiZDebugCS.cso", g_DebugPso);
}

void OcclusionCulling::Shutdown()
{
    g_HiZ[0].Reset();
    g_HiZ[1].Reset();
    g_ReducePso.Reset();
    g_CopyPso.Reset();
    g_OccluderDepth.Reset();
    g_OccluderDsv.Reset();
    g_DebugPso.Reset();
    g_DebugTexture.Reset();
    g_DebugReady = g_DebugEnabled = false;
    g_RootSignature.Reset();
    g_Heap.Reset();
    g_Device.Reset();
    g_Increment = g_Width = g_Height = g_MipCount = g_Phase = 0;
    g_PreviousIndex = 0;
    g_CurrentIndex = 1;
    g_PreviousValid = g_CurrentValid = false;
}

bool OcclusionCulling::Resize(UINT width, UINT height)
{
    if (!g_Device || !g_Heap || width == 0 || height == 0)
    {
        return false;
    }
    if (width == g_Width && height == g_Height && g_HiZ[0] && g_HiZ[1])
    {
        return true;
    }
    if (!GraphicsDevice::WaitForGpuIdle())
    {
        return false;
    }
    g_Width = width;
    g_Height = height;
    g_MipCount = min<UINT>(1u + static_cast<UINT>(floor(log2(static_cast<double>(max(width, height))))),
                           RendererState::g_kHIZ_MAX_MIPS);
    g_PreviousValid = g_CurrentValid = false;
    g_PreviousIndex = 0;
    g_CurrentIndex = 1;
    auto heapProperties = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    auto resourceDesc =
        CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_FLOAT, width, height, 1, static_cast<UINT16>(g_MipCount), 1, 0,
                                     D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    for (UINT texture = 0; texture < 2; ++texture)
    {
        g_HiZ[texture].Reset();
        if (FAILED(g_Device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &resourceDesc, D3D12FixBufferState(&heapProperties, &resourceDesc, ReadState()),
                                                     nullptr, IID_PPV_ARGS(&g_HiZ[texture]))))
        {
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Texture2D.MipLevels = g_MipCount;
        g_Device->CreateShaderResourceView(g_HiZ[texture].Get(), &srv,
                                           Cpu(RendererState::g_kHIZ_SRV_START_INDEX + texture));
        for (UINT mip = 0; mip < g_MipCount; ++mip)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC mipSrv = srv;
            mipSrv.Texture2D.MostDetailedMip = mip;
            mipSrv.Texture2D.MipLevels = 1;
            g_Device->CreateShaderResourceView(
                g_HiZ[texture].Get(), &mipSrv,
                Cpu(RendererState::g_kHIZ_MIP_SRV_START_INDEX + texture * RendererState::g_kHIZ_MAX_MIPS + mip));
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = DXGI_FORMAT_R32_FLOAT;
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            uav.Texture2D.MipSlice = mip;
            g_Device->CreateUnorderedAccessView(
                g_HiZ[texture].Get(), nullptr, &uav,
                Cpu(RendererState::g_kHIZ_UAV_START_INDEX + texture * RendererState::g_kHIZ_MAX_MIPS + mip));
        }
    }
    auto depthDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_TYPELESS, width, height, 1, 1, 1, 0,
                                                  D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    D3D12_CLEAR_VALUE clear{};
    clear.Format = DXGI_FORMAT_D32_FLOAT;
    clear.DepthStencil.Depth = 0.0f;
    g_OccluderDepth.Reset();
    if (FAILED(g_Device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                                 D3D12FixBufferState(&heapProperties, &depthDesc, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE), &clear,
                                                 IID_PPV_ARGS(&g_OccluderDepth))))
    {
        return false;
    }
    if (!g_OccluderDsv)
    {
        D3D12_DESCRIPTOR_HEAP_DESC desc{};
        desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        desc.NumDescriptors = 1;
        if (FAILED(g_Device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(&g_OccluderDsv))))
        {
            return false;
        }
    }
    D3D12_DEPTH_STENCIL_VIEW_DESC dsv{};
    dsv.Format = DXGI_FORMAT_D32_FLOAT;
    dsv.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    g_Device->CreateDepthStencilView(g_OccluderDepth.Get(), &dsv, g_OccluderDsv->GetCPUDescriptorHandleForHeapStart());
    D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
    srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srv.Format = DXGI_FORMAT_R32_FLOAT;
    srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srv.Texture2D.MipLevels = 1;
    g_Device->CreateShaderResourceView(g_OccluderDepth.Get(), &srv, Cpu(RendererState::g_kHIZ_SOURCE_SRV_INDEX));
    if (!g_DebugTexture)
    {
        const auto debugDesc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R8G8B8A8_UNORM, 320, 180, 1, 1, 1, 0,
                                                            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(g_Device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &debugDesc,
                                                     D3D12FixBufferState(&heapProperties, &debugDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), nullptr,
                                                     IID_PPV_ARGS(&g_DebugTexture))))
        {
            return false;
        }
        srv.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        g_Device->CreateShaderResourceView(g_DebugTexture.Get(), &srv, Cpu(RendererState::g_kHIZ_DEBUG_SRV_INDEX));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = srv.Format;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        g_Device->CreateUnorderedAccessView(g_DebugTexture.Get(), nullptr, &uav,
                                            Cpu(RendererState::g_kHIZ_DEBUG_UAV_INDEX));
    }
    return true;
}

bool OcclusionCulling::IsAvailable()
{
    return g_RootSignature && g_ReducePso && g_HiZ[0] && g_HiZ[1];
}

void OcclusionCulling::BeginPhaseOne()
{
    const bool planeChunks = MeshShaderPipeline::IsSupported() && ProceduralScene::HasResidentPlaneChunks();
    g_Phase = static_cast<UINT>((planeChunks || !GPUDrivenRenderer::IsActive() || VirtualGeometryTraversal::TwoPassActive()) &&
                                RendererSettings::GetTwoPhaseOcclusionEnabled() && IsAvailable());
    g_CurrentValid = false;
}

void OcclusionCulling::BuildCurrent(ID3D12GraphicsCommandList* commands, ID3D12Resource* depth)
{
    if (!commands || !depth || g_Phase != 1u || !IsAvailable())
    {
        return;
    }
    // 従来の呼び出し側は深度を COPY_SOURCE にする。グラフはその状態に戻す。
    const auto desc = depth->GetDesc();
    const auto srv = Gpu(desc.Width == GraphicsDevice::GetWidth() && desc.Height == GraphicsDevice::GetHeight()
                             ? RendererState::g_kDEPTH_SRV_INDEX
                             : RendererState::g_kLOW_RES_DEPTH_SRV_INDEX);
    BuildPyramid(commands, depth, srv, D3D12_RESOURCE_STATE_COPY_SOURCE);
}

void OcclusionCulling::BuildTemporal(ID3D12GraphicsCommandList* commands, ID3D12Resource* depth,
                                     D3D12_GPU_DESCRIPTOR_HANDLE srv)
{
    BuildPyramid(commands, depth, srv, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
}

void OcclusionCulling::BuildPyramid(ID3D12GraphicsCommandList* commands, ID3D12Resource* depth,
                                    D3D12_GPU_DESCRIPTOR_HANDLE srv, D3D12_RESOURCE_STATES depthState)
{
    if (!commands || !depth || !IsAvailable())
    {
        return;
    }

    RenderProfiler::ScopedEvent profile("Hi-Z Build", commands);

    ID3D12Resource* currentHiZ = g_HiZ[g_CurrentIndex].Get();
    const UINT textureDescriptorOffset = g_CurrentIndex * RendererState::g_kHIZ_MAX_MIPS;
    const UINT uavBase = RendererState::g_kHIZ_UAV_START_INDEX + textureDescriptorOffset;
    const UINT mipSrvBase = RendererState::g_kHIZ_MIP_SRV_START_INDEX + textureDescriptorOffset;
    const bool transitionDepth = depthState != D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    auto mipWidth = [](UINT mip) -> UINT {
        return max(g_Width >> mip, 1u);
    };
    auto mipHeight = [](UINT mip) -> UINT {
        return max(g_Height >> mip, 1u);
    };
    auto isExactHalf = [&](UINT srcMip, UINT dstMip) -> bool {
        return mipWidth(srcMip) == mipWidth(dstMip) * 2u && mipHeight(srcMip) == mipHeight(dstMip) * 2u;
    };

    // Track which Hi-Z subresources have already transitioned from UAV back to ReadState().
    bool mipInReadState[RendererState::g_kHIZ_MAX_MIPS]{};

    D3D12_RESOURCE_BARRIER startBarriers[2]{};
    UINT startBarrierCount = 0;
    if (transitionDepth)
    {
        startBarriers[startBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            depth, depthState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
    }
    startBarriers[startBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
        currentHiZ, ReadState(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
    commands->ResourceBarrier(startBarrierCount, startBarriers);

    ID3D12DescriptorHeap* heap = g_Heap.Get();
    commands->SetDescriptorHeaps(1, &heap);
    commands->SetComputeRootSignature(g_RootSignature.Get());

    auto bindDestinationMips = [&](UINT firstMip) {
        const UINT lastValidMip = g_MipCount - 1u;
        commands->SetComputeRootDescriptorTable(1, Gpu(uavBase + min(firstMip, lastValidMip)));
        commands->SetComputeRootDescriptorTable(3, Gpu(uavBase + min(firstMip + 1u, lastValidMip)));
        commands->SetComputeRootDescriptorTable(4, Gpu(uavBase + min(firstMip + 2u, lastValidMip)));
        commands->SetComputeRootDescriptorTable(5, Gpu(uavBase + min(firstMip + 3u, lastValidMip)));
    };

    // Pass 0: Copy source depth into mip 0 and fuse up to 3 exact 2x2 child mips in LDS.
    UINT copyBatchMips = 1u;
    while (copyBatchMips < 4u && copyBatchMips < g_MipCount &&
           isExactHalf(copyBatchMips - 1u, copyBatchMips))
    {
        ++copyBatchMips;
    }

    commands->SetPipelineState(g_CopyPso.Get());
    commands->SetComputeRootDescriptorTable(0, srv);
    bindDestinationMips(0u);
#ifdef _DEBUG
    char copyMarker[160]{};
    sprintf_s(copyMarker, "Hi-Z copy+batch mips 0..%u/%u %ux%u texture=%u", copyBatchMips - 1u, g_MipCount,
              g_Width, g_Height, g_CurrentIndex);
    GpuMarkers::Write(commands, copyMarker);
#endif
    const UINT copyConstants[8] = {g_Width, g_Height, g_Width, g_Height, 0u, 1u, copyBatchMips, 0u};
    commands->SetComputeRoot32BitConstants(2, 8, copyConstants, 0);
    commands->Dispatch((g_Width + 15u) / 16u, (g_Height + 15u) / 16u, 1u);

    // Remaining mips: use multi-mip 2x2 LDS reduction when consecutive mips halve evenly,
    // and conservative rational reduction on odd-dimension transitions.
    if (copyBatchMips < g_MipCount)
    {
        commands->SetPipelineState(g_ReducePso.Get());
    }

    UINT mip = copyBatchMips;
    while (mip < g_MipCount)
    {
        const UINT sourceMip = mip - 1u;
        if (!mipInReadState[sourceMip])
        {
            const auto sourceToRead = CD3DX12_RESOURCE_BARRIER::Transition(
                currentHiZ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ReadState(), sourceMip);
            commands->ResourceBarrier(1, &sourceToRead);
            mipInReadState[sourceMip] = true;
        }

        const UINT dstWidth = mipWidth(mip);
        const UINT dstHeight = mipHeight(mip);
        const UINT srcWidth = mipWidth(sourceMip);
        const UINT srcHeight = mipHeight(sourceMip);
        const bool exactFirstStep = isExactHalf(sourceMip, mip);

        // The first step reads from the SRV and can handle odd source dimensions.
        // Only subsequent steps use aligned 2x2 tiles in groupshared memory.
        const UINT mode = exactFirstStep ? 1u : 0u;
        UINT batchMips = 1u;
        while (batchMips < 4u && mip + batchMips < g_MipCount &&
               isExactHalf(mip + batchMips - 1u, mip + batchMips))
        {
            ++batchMips;
        }

        commands->SetComputeRootDescriptorTable(0, Gpu(mipSrvBase + sourceMip));
        bindDestinationMips(mip);
#ifdef _DEBUG
        char reduceMarker[160]{};
        sprintf_s(reduceMarker, "Hi-Z reduce mips %u..%u/%u %ux%u mode=%u texture=%u", mip, mip + batchMips - 1u,
                  g_MipCount, dstWidth, dstHeight, mode, g_CurrentIndex);
        GpuMarkers::Write(commands, reduceMarker);
#endif
        const UINT reduceConstants[8] = {dstWidth, dstHeight, srcWidth, srcHeight, 0u, mode, batchMips, 0u};
        commands->SetComputeRoot32BitConstants(2, 8, reduceConstants, 0);
        commands->Dispatch((dstWidth + 7u) / 8u, (dstHeight + 7u) / 8u, 1u);

        mip += batchMips;
    }

    // Batch all final transitions (depth restoration + remaining UAV mips + optional debug preview).
    D3D12_RESOURCE_BARRIER endBarriers[RendererState::g_kHIZ_MAX_MIPS + 2]{};
    UINT endBarrierCount = 0;
    if (transitionDepth)
    {
        endBarriers[endBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            depth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, depthState);
    }
    for (UINT subresource = 0; subresource < g_MipCount; ++subresource)
    {
        if (!mipInReadState[subresource])
        {
            endBarriers[endBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                currentHiZ, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, ReadState(), subresource);
        }
    }
    const bool runDebugPreview = g_DebugEnabled && g_DebugTexture;
    if (runDebugPreview)
    {
        endBarriers[endBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            g_DebugTexture.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    }
    if (endBarrierCount > 0)
    {
        commands->ResourceBarrier(endBarrierCount, endBarriers);
    }

    if (runDebugPreview)
    {
        const UINT previewMip = min(g_DebugMip, g_MipCount - 1u);
        commands->SetPipelineState(g_DebugPso.Get());
        commands->SetComputeRootDescriptorTable(0, Gpu(mipSrvBase + previewMip));
        commands->SetComputeRootDescriptorTable(1, Gpu(RendererState::g_kHIZ_DEBUG_UAV_INDEX));
        const UINT debugConstants[8] = {320u, 180u, mipWidth(previewMip), mipHeight(previewMip), 0u, 0u, 1u, 0u};
        commands->SetComputeRoot32BitConstants(2, 8, debugConstants, 0);
        commands->Dispatch(40u, 23u, 1u);
        const auto debugToRead = CD3DX12_RESOURCE_BARRIER::Transition(
            g_DebugTexture.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        commands->ResourceBarrier(1, &debugToRead);
        g_DebugReady = true;
    }

    g_CurrentValid = true;
}

void OcclusionCulling::InvalidateHistory()
{
    g_PreviousValid = false;
}

ID3D12Resource* OcclusionCulling::GetPreviousResource()
{
    return g_HiZ[g_PreviousIndex].Get();
}

ID3D12Resource* OcclusionCulling::GetCurrentResource()
{
    return g_HiZ[g_CurrentIndex].Get();
}

ID3D12Resource* OcclusionCulling::GetOccluderDepth()
{
    return g_OccluderDepth.Get();
}

D3D12_CPU_DESCRIPTOR_HANDLE OcclusionCulling::GetOccluderDsv()
{
    return g_OccluderDsv->GetCPUDescriptorHandleForHeapStart();
}

D3D12_GPU_DESCRIPTOR_HANDLE OcclusionCulling::GetOccluderSrv()
{
    return Gpu(RendererState::g_kHIZ_SOURCE_SRV_INDEX);
}

D3D12_GPU_DESCRIPTOR_HANDLE OcclusionCulling::GetDebugMipSrv(UINT mip)
{
    if (g_DebugReady)
    {
        return Gpu(RendererState::g_kHIZ_DEBUG_SRV_INDEX);
    }
    return Gpu(RendererState::g_kHIZ_MIP_SRV_START_INDEX + g_PreviousIndex * RendererState::g_kHIZ_MAX_MIPS +
               min(mip, g_MipCount - 1));
}

void OcclusionCulling::SetDebugPreview(UINT mip, bool enabled)
{
    g_DebugMip = mip;
    g_DebugEnabled = enabled;
}

void OcclusionCulling::BeginPhaseTwo()
{
    if (g_Phase == 1u && g_CurrentValid)
    {
        g_Phase = 2u;
    }
}

void OcclusionCulling::EndFrame()
{
    if (g_CurrentValid)
    {
        g_PreviousIndex = g_CurrentIndex;
        g_CurrentIndex = 1u - g_CurrentIndex;
        g_PreviousValid = true;
    }
    g_CurrentValid = false;
    g_Phase = 0;
}

UINT OcclusionCulling::GetPhase()
{
    return g_Phase;
}

D3D12_GPU_DESCRIPTOR_HANDLE OcclusionCulling::GetPreviousSrv()
{
    return Gpu(RendererState::g_kHIZ_SRV_START_INDEX + g_PreviousIndex);
}

D3D12_GPU_DESCRIPTOR_HANDLE OcclusionCulling::GetCurrentSrv()
{
    return Gpu(RendererState::g_kHIZ_SRV_START_INDEX + g_CurrentIndex);
}

bool OcclusionCulling::HasPrevious()
{
    return g_PreviousValid;
}

bool OcclusionCulling::HasCurrent()
{
    return g_CurrentValid;
}

UINT OcclusionCulling::GetWidth()
{
    return g_Width;
}

UINT OcclusionCulling::GetHeight()
{
    return g_Height;
}

UINT OcclusionCulling::GetMipCount()
{
    return g_MipCount;
}

