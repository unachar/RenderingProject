#include "pch.h"
#include "cloud/cloudrenderer.h"
#include "rendertargets.h"
#include "texturemanager.h"
#include "spatialupscaler.h"
#include "screenspaceeffects.h"
#include "graphicsdevice.h"
#include "gpumemorybudget.h"
#include "graphicslog.h"

void RenderTargets::GetGBufferClearColor(UINT index, float outColor[4])
{
    outColor[0] = 0.0f;
    outColor[1] = 0.0f;
    outColor[2] = 0.0f;
    outColor[3] = 0.0f;

    if (index == static_cast<UINT>(GBufferType::BASE_COLOR))
    {
        outColor[0] = RendererState::m_kSceneClearColor[0];
        outColor[1] = RendererState::m_kSceneClearColor[1];
        outColor[2] = RendererState::m_kSceneClearColor[2];
        outColor[3] = RendererState::m_kSceneClearColor[3];
    }
    else if (index == static_cast<UINT>(GBufferType::NORMAL))
    {
        outColor[3] = 1.0f;
    }
    else if (index == static_cast<UINT>(GBufferType::DEPTH))
    {
        outColor[0] = 0.0f;
        outColor[1] = 0.0f;
        outColor[2] = 0.0f;
        outColor[3] = 0.0f;
    }
    else if (index == static_cast<UINT>(GBufferType::MATERIAL))
    {
        outColor[3] = -1.0f;
    }
    else if (index == static_cast<UINT>(GBufferType::ATMOSPHERE) ||
             index == static_cast<UINT>(GBufferType::EMISSION_AO))
    {
        outColor[3] = 1.0f;
    }
    else if (index == static_cast<UINT>(GBufferType::VELOCITY))
    {
        outColor[0] = 0.5f;
        outColor[1] = 0.5f;
    }
}

void RenderTargets::ReleaseGBufferResources()
{
    for (UINT i = 0; i < g_kGBUFFER_COUNT; ++i)
    {
        m_GBufferTargets[i].Reset();
        m_GBufferRtvHandles[i] = {};
        m_GBufferSrvHandles[i] = {};
    }
    m_LowResDepthBuffer.Reset();
}

bool RenderTargets::CreateDepthBuffer()
{
    UINT dsvHeapSize = g_kLOW_DEPTH_READ_DSV_INDEX + 1;
    D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc{};
    dsvHeapDesc.NumDescriptors = dsvHeapSize;
    dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
    HRESULT hr = m_Device->CreateDescriptorHeap(&dsvHeapDesc, IID_PPV_ARGS(&m_DsvHeap));
    if (FAILED(hr))
    {
        Debug::Log("ERROR: CreateDescriptorHeap(DSV) failed\n");
        return false;
    }

    auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);

    UINT dsvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);

    D3D12_RESOURCE_DESC depthDesc{};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = m_Width;
    depthDesc.Height = m_Height;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels = 1;
    depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = DXGI_FORMAT_D32_FLOAT;
    clearValue.DepthStencil.Depth = 0.0f;
    clearValue.DepthStencil.Stencil = 0;

    hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                           D3D12FixBufferState(&heapProps, &depthDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clearValue,
                                           IID_PPV_ARGS(&m_DepthStencilBuffer));
    if (FAILED(hr))
    {
        Debug::Log("ERROR: CreateCommittedResource(Depth) failed\n");
        return false;
    }

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_Device->CreateDepthStencilView(m_DepthStencilBuffer.Get(), &dsvDesc,
                                     m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    dsvDesc.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    m_Device->CreateDepthStencilView(m_DepthStencilBuffer.Get(), &dsvDesc,
                                     CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(),
                                                                   g_kFULL_DEPTH_READ_DSV_INDEX, dsvIncrement));
    m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    UINT cbvIncrementDepth = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    CD3DX12_CPU_DESCRIPTOR_HANDLE depthSrvCpuHandle(m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
                                                    RendererState::g_kDEPTH_SRV_INDEX, cbvIncrementDepth);
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
    depthSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    depthSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrvDesc.Texture2D.MipLevels = 1;
    m_Device->CreateShaderResourceView(m_DepthStencilBuffer.Get(), &depthSrvDesc, depthSrvCpuHandle);

    UINT lowResDsvIndex = 1 + RendererState::g_kMAX_SHADOW_LIGHTS;
    CD3DX12_CPU_DESCRIPTOR_HANDLE lowResDsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), lowResDsvIndex,
                                                  dsvIncrement);
    m_LowResDsvHandle = lowResDsvHandle;

    return true;
}

bool RenderTargets::EnsureDepthBufferSize(UINT width, UINT height)
{
    if (width == 0 || height == 0 || !m_Device || !m_DsvHeap || !m_CbvHeap)
    {
        return false;
    }

    if (m_DepthStencilBuffer)
    {
        const D3D12_RESOURCE_DESC currentDesc = m_DepthStencilBuffer->GetDesc();
        if (currentDesc.Width == width && currentDesc.Height == height)
        {
            return true;
        }
    }

    D3D12_RESOURCE_DESC depthDesc{};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = width;
    depthDesc.Height = height;
    depthDesc.DepthOrArraySize = 1;
    depthDesc.MipLevels = 1;
    depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL;

    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = DXGI_FORMAT_D32_FLOAT;
    clearValue.DepthStencil.Depth = 0.0f;
    clearValue.DepthStencil.Stencil = 0;

    auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> replacement;
    const HRESULT hr = m_Device->CreateCommittedResource(
        &heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
        D3D12FixBufferState(&heapProps, &depthDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clearValue,
        IID_PPV_ARGS(&replacement));
    if (FAILED(hr))
    {
        Debug::Log("ERROR: EnsureDepthBufferSize CreateCommittedResource(Depth %u x %u) failed\n", width, height);
        return false;
    }

    const UINT dsvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_Device->CreateDepthStencilView(replacement.Get(), &dsvDesc,
                                     m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    dsvDesc.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    m_Device->CreateDepthStencilView(
        replacement.Get(), &dsvDesc,
        CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), g_kFULL_DEPTH_READ_DSV_INDEX,
                                      dsvIncrement));

    const UINT cbvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
    depthSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    depthSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrvDesc.Texture2D.MipLevels = 1;
    m_Device->CreateShaderResourceView(
        replacement.Get(), &depthSrvDesc,
        CD3DX12_CPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
                                      RendererState::g_kDEPTH_SRV_INDEX, cbvIncrement));

    m_DepthStencilBuffer = move(replacement);
    m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    return true;
}

bool RenderTargets::CreateShadowDepthBuffer(UINT layers, UINT resolution)
{
    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = DXGI_FORMAT_D32_FLOAT;
    clearValue.DepthStencil.Depth = 1.0f;
    clearValue.DepthStencil.Stencil = 0;
    auto depthDesc =
        CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32_TYPELESS, resolution, resolution, static_cast<UINT16>(layers), 1,
                                     1, 0, D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    ComPtr<ID3D12Resource> replacement;
    HRESULT hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                                   D3D12FixBufferState(&heapProps, &depthDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clearValue,
                                                   IID_PPV_ARGS(&replacement));
    if (FAILED(hr))
    {
        Debug::Log("ERROR: CreateCommittedResource(ShadowDepth) failed\n");
        return false;
    }
    auto dsvHeap = m_DsvHeap;
    if (!dsvHeap)
    {
        D3D12_DESCRIPTOR_HEAP_DESC dsvHeapDesc{};
        dsvHeapDesc.NumDescriptors = g_kLOW_DEPTH_READ_DSV_INDEX + 1;
        dsvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        hr = m_Device->CreateDescriptorHeap(&dsvHeapDesc, IID_PPV_ARGS(&dsvHeap));
        if (FAILED(hr))
        {
            Debug::Log("ERROR: CreateDescriptorHeap(DSV) failed\n");
            return false;
        }
    }
    auto constants = m_ShadowConstantBuffer;
    void* mappedConstants = m_pShadowCbvDataBegin;
    if (!constants)
    {
        auto cbDesc = CD3DX12_RESOURCE_DESC::Buffer(RendererState::g_kSHADOW_CB_ALIGNED_SIZE *
                                                    RendererState::g_kSHADOW_CB_SLOT_COUNT);
        auto cbHeapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
        hr = m_Device->CreateCommittedResource(&cbHeapProps, D3D12_HEAP_FLAG_NONE, &cbDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&constants));
        if (FAILED(hr))
        {
            Debug::Log("ERROR: CreateCommittedResource(Shadow CB) failed\n");
            return false;
        }
        CD3DX12_RANGE readRange(0, 0);
        if (FAILED(constants->Map(0, &readRange, &mappedConstants)))
        {
            Debug::Log("ERROR: Map(Shadow CB) failed\n");
            return false;
        }
    }
    const UINT dsvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    for (UINT i = 0; i < layers; ++i)
    {
        D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
        dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
        dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
        dsvDesc.Texture2DArray.MipSlice = 0;
        dsvDesc.Texture2DArray.FirstArraySlice = i;
        dsvDesc.Texture2DArray.ArraySize = 1;
        CD3DX12_CPU_DESCRIPTOR_HANDLE shadowDsvHandle(dsvHeap->GetCPUDescriptorHandleForHeapStart(), 1 + i,
                                                      dsvIncrement);
        m_Device->CreateDepthStencilView(replacement.Get(), &dsvDesc, shadowDsvHandle);
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
    srvDesc.Texture2DArray.MostDetailedMip = 0;
    srvDesc.Texture2DArray.MipLevels = 1;
    srvDesc.Texture2DArray.FirstArraySlice = 0;
    srvDesc.Texture2DArray.ArraySize = layers;
    CD3DX12_CPU_DESCRIPTOR_HANDLE srvCpuHandle(m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
                                               RendererState::g_kSHADOW_SRV_INDEX, m_CbvIncrementSize);
    m_Device->CreateShaderResourceView(replacement.Get(), &srvDesc, srvCpuHandle);
    // Publish only after allocations, the constant-buffer map and all descriptor writes succeeded.
    m_ShadowDepthBuffer = move(replacement);
    m_DsvHeap = move(dsvHeap);
    m_ShadowConstantBuffer = move(constants);
    m_pShadowCbvDataBegin = mappedConstants;
    m_ShadowMapSize = resolution;
    m_ShadowViewport = CD3DX12_VIEWPORT(0.0f, 0.0f, static_cast<float>(resolution), static_cast<float>(resolution));
    m_ShadowScissorRect = CD3DX12_RECT(0, 0, resolution, resolution);
    return true;
}

bool RenderTargets::ConfigureShadowDepthBuffer(UINT layers, UINT resolution)
{
    layers = std::clamp(layers, 1u, g_kMAX_SHADOW_LIGHTS);
    resolution = resolution <= 1024 ? 1024 : g_kSHADOW_MAP_SIZE;
    if (m_ShadowDepthBuffer)
    {
        const auto desc = m_ShadowDepthBuffer->GetDesc();
        if (desc.Width == resolution && desc.DepthOrArraySize == layers)
        {
            return false;
        }
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
    }
    const bool created = CreateShadowDepthBuffer(layers, resolution);
    if (created)
    {
        WriteGraphicsLog("VRAM: shadow allocation %u x %u x %u, %.2f MiB\n", resolution, resolution, layers,
                         double(uint64_t(resolution) * resolution * layers * 4) / 1048576.0);
    }
    return created;
}

bool RenderTargets::EnsureScaledTaaAlternate()
{
    if (m_ScaledTaaAlternate || m_ScaledTaaAllocationAttempted)
    {
        return m_ScaledTaaAlternate.Get() != nullptr;
    }
    // Do not churn allocations on a VRAM-constrained device. Retry at the next target recreation.
    m_ScaledTaaAllocationAttempted = true;
    const auto desc = m_AaRenderTarget->GetDesc();
    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    if (FAILED(m_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, nullptr,
                                                 IID_PPV_ARGS(&m_ScaledTaaAlternate))))
    {
        Debug::Log("WARNING: scaled TAA history allocation failed; resolving current frame only.\n");
        return false;
    }
    m_ScaledTaaAlternate->SetName(L"Scaled TAA alternate output");
    m_Device->CreateRenderTargetView(m_ScaledTaaAlternate.Get(), nullptr, m_ScaledTaaAlternateRtv);
    // Unlike the old duplicate view of m_AaRenderTarget, this is a distinct texture.
    // The reserved slot has not been referenced by any draw in this target generation.
    m_Device->CreateShaderResourceView(m_ScaledTaaAlternate.Get(), nullptr,
        CD3DX12_CPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
                                      RendererState::g_kAA_HISTORY_SRV_INDEX, m_CbvIncrementSize));
    return true;
}

bool RenderTargets::CreateSceneRenderTarget()
{
    if (m_SceneWidth == 0 || m_SceneHeight == 0)
    {
        return true;
    }

    // Invalidate readers before releasing the old targets, including failed reallocations.
    ++m_SceneRenderTargetGeneration;
    ReleaseGBufferResources();
    for (auto& resource : m_RenderTargetResources)
    {
        resource.Reset();
    }
    m_RenderTargetRtvHandles = {};
    m_AaRenderTarget.Reset();
    m_ScaledTaaAlternate.Reset();
    m_ScaledTaaAllocationAttempted = false;
    m_RenderTargetSrvHandles = {};
    m_TransparentSceneCopy.Reset();
    m_TransparentAaArena.Reset();
    m_TransparentAaAliased = false;
    m_SceneRtvHeap.Reset();

    const UINT outputWidth = GraphicsDevice::GetOutputWidth();
    const UINT outputHeight = GraphicsDevice::GetOutputHeight();
    m_FullViewport = CD3DX12_VIEWPORT(0.0f, 0.0f, static_cast<float>(outputWidth), static_cast<float>(outputHeight));
    m_FullScissorRect = CD3DX12_RECT(0, 0, static_cast<LONG>(outputWidth), static_cast<LONG>(outputHeight));

    auto heapProps = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
    auto resDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, m_SceneWidth, m_SceneHeight, 1, 1, 1, 0,
                                                D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
    auto fullResDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, outputWidth, outputHeight, 1, 1, 1, 0,
                                                    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                                        D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);

    D3D12_CLEAR_VALUE clearValue{};
    clearValue.Format = m_SceneColorFormat;
    clearValue.Color[0] = m_kSceneClearColor[0];
    clearValue.Color[1] = m_kSceneClearColor[1];
    clearValue.Color[2] = m_kSceneClearColor[2];
    clearValue.Color[3] = m_kSceneClearColor[3];

    constexpr array<const wchar_t*, kRenderTargetCount> kRenderTargetNames = {
        L"Scene Lighting (Internal Resolution)", L"Post Process (Internal Resolution)", L"Pre-Upscale Antialiasing",
        L"Pre-Upscale TAA History", L"Editor Scene (Display Resolution)"};

    m_AliasRequested = GpuMemoryBudget::Options.Enabled && GpuMemoryBudget::Options.TransientAliasing;
    if (m_AliasRequested)
    {
        auto copyDesc = resDesc;
        copyDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
        const vector<TransientArena::Request> requests = {{copyDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 0, 0},
                                                          {resDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, 1, 1}};
        if (m_TransparentAaArena.Build(m_Device.Get(), requests))
        {
            m_TransparentSceneCopy = m_TransparentAaArena.Get(0);
            GetRenderTarget(RenderTargetType::PreUpscaleAa) = m_TransparentAaArena.Get(1);
            m_TransparentAaAliased = true;
            WriteGraphicsLog("VRAM: transparent/AA alias saved %.2f MiB\n",
                             double(m_TransparentAaArena.SavedBytes()) / 1048576.0);
        }
    }

    for (size_t i = 0; i < kRenderTargetCount; ++i)
    {
        const auto type = static_cast<RenderTargetType>(i);
        if (type == RenderTargetType::PreUpscaleAa && m_TransparentAaAliased)
        {
            continue;
        }
        const D3D12_RESOURCE_DESC* desc;
        if (type == RenderTargetType::EditorScene)
        {
            desc = &fullResDesc;
        }
        else
        {
            desc = &resDesc;
        }

        HRESULT hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, desc,
                                                       D3D12FixBufferState(&heapProps, desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clearValue,
                                                       IID_PPV_ARGS(&GetRenderTarget(type)));

        if (FAILED(hr))
        {
            return false;
        }

        GetRenderTarget(type)->SetName(kRenderTargetNames[i]);
    }

    // シーンターゲットと同じ大きさにし、半透明パスの前に不透明シーンを CopyResource で受け取る。
    // 半透明描画の屈折元として使う。
    auto transparentCopyDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, m_SceneWidth, m_SceneHeight, 1, 1, 1, 0,
                                                            D3D12_RESOURCE_FLAG_NONE);
    HRESULT hr = S_OK;
    if (!m_TransparentAaAliased)
    {
        hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &transparentCopyDesc,
                                               D3D12FixBufferState(&heapProps, &transparentCopyDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), nullptr,
                                               IID_PPV_ARGS(&m_TransparentSceneCopy));
        if (FAILED(hr))
        {
            return false;
        }
    }
    m_TransparentSceneCopy->SetName(L"TransparentSceneCopy");

    D3D12_DESCRIPTOR_HEAP_DESC rtvHeapDesc{};
    UINT rtvCount;
    if ((m_RenderMode == RenderMode::DEFERRED))
    {
        rtvCount = (4 + g_kGBUFFER_COUNT);
    }
    else
    {
        rtvCount = 4;
    }
    rtvHeapDesc.NumDescriptors = rtvCount + 2 + CloudRenderer::kRtvCount;
    rtvHeapDesc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    hr = m_Device->CreateDescriptorHeap(&rtvHeapDesc, IID_PPV_ARGS(&m_SceneRtvHeap));
    if (FAILED(hr))
    {
        return false;
    }

    UINT cbvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    UINT rtvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    const D3D12_CPU_DESCRIPTOR_HANDLE rtvHeapStart = m_SceneRtvHeap->GetCPUDescriptorHandleForHeapStart();
    CloudRenderer::Resize(CD3DX12_CPU_DESCRIPTOR_HANDLE(rtvHeapStart, rtvCount + 1, rtvIncrement), rtvIncrement);

    constexpr array<RenderTargetType, 4> kRtvRenderTargets = {RenderTargetType::Scene, RenderTargetType::EditorScene,
                                                              RenderTargetType::PostProcess,
                                                              RenderTargetType::PreUpscaleAa};

    for (UINT i = 0; i < static_cast<UINT>(kRtvRenderTargets.size()); ++i)
    {
        const RenderTargetType type = kRtvRenderTargets[i];
        GetRenderTargetRtvHandle(type) = CD3DX12_CPU_DESCRIPTOR_HANDLE(rtvHeapStart, i, rtvIncrement);
        m_Device->CreateRenderTargetView(GetRenderTarget(type).Get(), nullptr, GetRenderTargetRtvHandle(type));
    }

    constexpr array<UINT, kRenderTargetCount> kRenderTargetSrvIndices = {
        RendererState::g_kSCENE_SRV_INDEX, RendererState::g_kPOST_PROCESS_SRV_INDEX,
        RendererState::g_kPRE_UPSCALE_AA_SRV_INDEX, RendererState::g_kPRE_UPSCALE_AA_HISTORY_SRV_INDEX,
        RendererState::g_kEDITOR_SCENE_SRV_INDEX};

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Format = m_SceneColorFormat;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Texture2D.MipLevels = 1;

    const D3D12_GPU_DESCRIPTOR_HANDLE cbvHeapGpuStart = m_CbvHeap->GetGPUDescriptorHandleForHeapStart();
    const D3D12_CPU_DESCRIPTOR_HANDLE cbvHeapCpuStart = m_CbvHeap->GetCPUDescriptorHandleForHeapStart();

    for (size_t i = 0; i < kRenderTargetCount; ++i)
    {
        const auto type = static_cast<RenderTargetType>(i);
        const UINT srvIndex = kRenderTargetSrvIndices[i];

        GetRenderTargetSrvHandle(type) = CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, srvIndex, cbvIncrement);

        const CD3DX12_CPU_DESCRIPTOR_HANDLE srvCpuHandle(cbvHeapCpuStart, srvIndex, cbvIncrement);

        m_Device->CreateShaderResourceView(GetRenderTarget(type).Get(), &srvDesc, srvCpuHandle);
    }

    m_EditorSceneUavHandle =
        CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, RendererState::g_kEDITOR_SCENE_UAV_INDEX, cbvIncrement);

    D3D12_UNORDERED_ACCESS_VIEW_DESC editorUavDesc{};
    editorUavDesc.Format = m_SceneColorFormat;
    editorUavDesc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    m_Device->CreateUnorderedAccessView(
        GetRenderTarget(RenderTargetType::EditorScene).Get(), nullptr, &editorUavDesc,
        CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, RendererState::g_kEDITOR_SCENE_UAV_INDEX, cbvIncrement));

    m_TransparentSceneSrvHandle =
        CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, RendererState::g_kTRANSPARENT_SCENE_SRV_INDEX, cbvIncrement);
    const CD3DX12_CPU_DESCRIPTOR_HANDLE transparentSceneSrvCpuHandle(
        cbvHeapCpuStart, RendererState::g_kTRANSPARENT_SCENE_SRV_INDEX, cbvIncrement);
    m_Device->CreateShaderResourceView(m_TransparentSceneCopy.Get(), &srvDesc, transparentSceneSrvCpuHandle);

    {
        auto aaDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_SceneColorFormat, outputWidth, outputHeight, 1, 1, 1, 0,
                                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        D3D12_CLEAR_VALUE aaClear{};
        aaClear.Format = m_SceneColorFormat;
        aaClear.Color[0] = m_kSceneClearColor[0];
        aaClear.Color[1] = m_kSceneClearColor[1];
        aaClear.Color[2] = m_kSceneClearColor[2];
        aaClear.Color[3] = m_kSceneClearColor[3];
        hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &aaDesc,
                                               D3D12FixBufferState(&heapProps, &aaDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &aaClear,
                                               IID_PPV_ARGS(&m_AaRenderTarget));
        if (FAILED(hr))
        {
            return false;
        }
        m_AaRenderTarget->SetName(L"AaRenderTarget");

        UINT rtvHeapSize = rtvIncrement;
        UINT aaRtvOffset = rtvCount;
        m_AaRtvHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(rtvHeapStart, aaRtvOffset, rtvHeapSize);
        m_Device->CreateRenderTargetView(m_AaRenderTarget.Get(), nullptr, m_AaRtvHandle);
        // Leave the existing G-buffer and cloud RTV offsets unchanged.
        m_ScaledTaaAlternateRtv = CD3DX12_CPU_DESCRIPTOR_HANDLE(rtvHeapStart, rtvCount + 1 + CloudRenderer::kRtvCount,
                                                                rtvIncrement);
        m_ScaledTaaAlternateSrv = CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart,
                                                                RendererState::g_kAA_HISTORY_SRV_INDEX, cbvIncrement);

        m_AaSrvHandle = CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, RendererState::g_kAA_SRV_INDEX, cbvIncrement);
        const CD3DX12_CPU_DESCRIPTOR_HANDLE aaSrvCpuHandle(cbvHeapCpuStart, RendererState::g_kAA_SRV_INDEX,
                                                           cbvIncrement);

        D3D12_SHADER_RESOURCE_VIEW_DESC aaSrvDesc{};
        aaSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        aaSrvDesc.Format = m_SceneColorFormat;
        aaSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        aaSrvDesc.Texture2D.MipLevels = 1;
        m_Device->CreateShaderResourceView(m_AaRenderTarget.Get(), &aaSrvDesc, aaSrvCpuHandle);

        // No velocity or material G-buffer is produced in forward mode. A typed null
        // Texture2D reads as zero (including BA); an uninitialized descriptor is not a zero texture.
        D3D12_SHADER_RESOURCE_VIEW_DESC nullAuxDesc = aaSrvDesc;
        nullAuxDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        m_Device->CreateShaderResourceView(nullptr, &nullAuxDesc,
            CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, RendererState::g_kVELOCITY_CALCULATION_SRV_INDEX,
                                          cbvIncrement));
        m_TaaFrameIndex = 0;
    }

    if (m_EnvironmentTextureSrvIndex < 0)
    {
        m_EnvironmentTextureSrvIndex = TextureManager::LoadTexture("asset\\model\\sky\\charolettenbrunn_park_2k.DDS");
    }

    if (m_RenderMode == RenderMode::DEFERRED)
    {
        UINT gbufferWidth = m_SceneWidth;
        UINT gbufferHeight = m_SceneHeight;
        CD3DX12_CPU_DESCRIPTOR_HANDLE gbufferRtvHandle(rtvHeapStart, 4, rtvIncrement);
        for (UINT i = 0; i < g_kGBUFFER_COUNT; ++i)
        {
            // DeferredLightingPS は 3x3 深度考慮バイラテラル再構成を持つため、一定以上の解像度では
            // 解像度スケールに依らず大気バッファを半解像度で生成してピクセル数を 1/4 に抑える。
            const bool halfResolutionAtmosphere =
                i == static_cast<UINT>(GBufferType::ATMOSPHERE) && gbufferWidth >= 320u && gbufferHeight >= 180u;
            const bool halfResolutionBloom = i == static_cast<UINT>(GBufferType::BLOOM);
            UINT targetWidth;
            if ((halfResolutionAtmosphere || halfResolutionBloom))
            {
                targetWidth = max((gbufferWidth + 1u) / 2u, 1u);
            }
            else
            {
                targetWidth = gbufferWidth;
            }
            UINT targetHeight;
            if ((halfResolutionAtmosphere || halfResolutionBloom))
            {
                targetHeight = max((gbufferHeight + 1u) / 2u, 1u);
            }
            else
            {
                targetHeight = gbufferHeight;
            }
            D3D12_RESOURCE_FLAGS gbufferFlags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
            if (i < g_kGEOMETRY_GBUFFER_COUNT)
            {
                gbufferFlags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            }
            auto gbufferDesc = CD3DX12_RESOURCE_DESC::Tex2D(m_kDeferredRtvFormats[i], targetWidth, targetHeight, 1, 1,
                                                            1, 0, gbufferFlags);

            D3D12_CLEAR_VALUE gbufferClear{};
            gbufferClear.Format = m_kDeferredRtvFormats[i];
            GetGBufferClearColor(i, gbufferClear.Color);

            hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &gbufferDesc,
                                                   D3D12FixBufferState(&heapProps, &gbufferDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &gbufferClear,
                                                   IID_PPV_ARGS(&m_GBufferTargets[i]));
            if (FAILED(hr))
            {
                return false;
            }

            m_GBufferTargets[i]->SetName(g_GBufferTargetNames[i]);

            D3D12_RENDER_TARGET_VIEW_DESC gbufferRtvDesc{};
            gbufferRtvDesc.Format = m_kDeferredRtvFormats[i];
            gbufferRtvDesc.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
            m_Device->CreateRenderTargetView(m_GBufferTargets[i].Get(), &gbufferRtvDesc, gbufferRtvHandle);
            m_GBufferRtvHandles[i] = gbufferRtvHandle;

            const UINT gbufferSrvIndex = RendererState::g_kGBUFFER_SRV_START_INDEX + i;
            CD3DX12_CPU_DESCRIPTOR_HANDLE gbufferSrvCpuHandle(cbvHeapCpuStart, gbufferSrvIndex, cbvIncrement);
            m_GBufferSrvHandles[i] = CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, gbufferSrvIndex, cbvIncrement);

            D3D12_SHADER_RESOURCE_VIEW_DESC gbufferSrvDesc{};
            gbufferSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            gbufferSrvDesc.Format = m_kDeferredRtvFormats[i];
            gbufferSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            gbufferSrvDesc.Texture2D.MipLevels = 1;
            m_Device->CreateShaderResourceView(m_GBufferTargets[i].Get(), &gbufferSrvDesc, gbufferSrvCpuHandle);
            if (i < g_kGEOMETRY_GBUFFER_COUNT)
            {
                D3D12_UNORDERED_ACCESS_VIEW_DESC gbufferUav{};
                gbufferUav.Format = m_kDeferredRtvFormats[i];
                gbufferUav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
                m_Device->CreateUnorderedAccessView(
                    m_GBufferTargets[i].Get(), nullptr, &gbufferUav,
                    CD3DX12_CPU_DESCRIPTOR_HANDLE(cbvHeapCpuStart, g_kGBUFFER_UAV_START_INDEX + i, cbvIncrement));
            }

            gbufferRtvHandle.Offset(1, rtvIncrement);
        }
    }

    if (!SpatialUpscaler::Resize(outputWidth, outputHeight, m_SceneColorFormat))
    {
        Debug::Log("WARNING: SpatialUpscaler::Resize(%u, %u) failed; FSR1 falls back to bilateral.\n", outputWidth,
                   outputHeight);
    }
    if (!ScreenSpaceEffects::Resize(m_SceneWidth, m_SceneHeight, m_SceneColorFormat))
    {
        Debug::Log("WARNING: ScreenSpaceEffects::Resize(%u, %u) failed; SSAO/SSGI disabled.\n", m_SceneWidth,
                   m_SceneHeight);
    }

    return true;
}

void RenderTargets::ResizeScene(UINT width, UINT height)
{
    m_SceneWidth = width;
    m_SceneHeight = height;
    CreateSceneRenderTarget();
}

D3D12_CPU_DESCRIPTOR_HANDLE RenderTargets::GetImGuiCpuHandle()
{
    UINT cbvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return CD3DX12_CPU_DESCRIPTOR_HANDLE(
        m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
        RendererState::g_kENGINE_DESCRIPTOR_END + 1 + RendererState::g_kTHUMBNAIL_DESCRIPTOR_COUNT, cbvIncrement);
}

D3D12_GPU_DESCRIPTOR_HANDLE RenderTargets::GetImGuiGpuHandle()
{
    UINT cbvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    return CD3DX12_GPU_DESCRIPTOR_HANDLE(
        m_CbvHeap->GetGPUDescriptorHandleForHeapStart(),
        RendererState::g_kENGINE_DESCRIPTOR_END + 1 + RendererState::g_kTHUMBNAIL_DESCRIPTOR_COUNT, cbvIncrement);
}

void RenderTargets::UpdateMemoryPolicy()
{
    const bool alias = GpuMemoryBudget::Options.Enabled && GpuMemoryBudget::Options.TransientAliasing;
    if (alias != m_AliasRequested && GraphicsDevice::WaitForGpuIdle())
    {
        CreateSceneRenderTarget();
    }
}

