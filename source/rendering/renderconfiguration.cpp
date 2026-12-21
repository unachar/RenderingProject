#include "pch.h"
#include "renderconfiguration.h"
#include "graphicslog.h"
#include "graphicsdevice.h"
#include "rendertargets.h"
#include "componentmanager.h"
#include "world.h"
#include "psomanager.h"
#include "postprocessmaterial.h"
#include "renderersettings.h"
#include "temporalupscaler.h"

void RenderConfiguration::Resize(UINT width, UINT height)
{
    if (!m_SwapChain || !m_Device)
    {
        return;
    }
    if (width == 0 || height == 0)
    {
        return;
    }
    if (width == m_Width && height == m_Height)
    {
        return;
    }
    if (!GraphicsDevice::CheckDeviceHealth(S_OK, "Resize begin"))
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    if (m_CommandQueue && !GraphicsDevice::WaitForGpuIdle())
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    for (UINT n = 0; n < g_kFRAME_COUNT; n++)
    {
        m_RenderTargets[n].Reset();
    }

    m_DepthStencilBuffer.Reset();

    UINT tearingFlag;
    if (m_AllowTearing)
    {
        tearingFlag = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
    }
    else
    {
        tearingFlag = 0;
    }
    HRESULT hr = m_SwapChain->ResizeBuffers(g_kFRAME_COUNT, width, height, DXGI_FORMAT_R8G8B8A8_UNORM,
                                            DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT | (tearingFlag));
    if (FAILED(hr))
    {
        WriteGraphicsLog("ERROR: ResizeBuffers failed\n");
        GraphicsDevice::CheckDeviceHealth(hr, "ResizeBuffers");
        return;
    }

    m_FrameIndex = m_SwapChain->GetCurrentBackBufferIndex();

    UINT rtvSize = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle(m_RtvHeap->GetCPUDescriptorHandleForHeapStart());
    for (UINT n = 0; n < g_kFRAME_COUNT; n++)
    {
        m_SwapChain->GetBuffer(n, IID_PPV_ARGS(&m_RenderTargets[n]));
        m_Device->CreateRenderTargetView(m_RenderTargets[n].Get(), nullptr, rtvHandle);
        rtvHandle.Offset(1, rtvSize);
    }

    const UINT outputWidth = TemporalUpscaler::ResolveOutputWidth(width);
    const UINT outputHeight = TemporalUpscaler::ResolveOutputHeight(height);
    const UINT sceneWidth = max((UINT)roundf(outputWidth * m_ResolutionScale), 1u);
    const UINT sceneHeight = max((UINT)roundf(outputHeight * m_ResolutionScale), 1u);
    const UINT depthWidth = (std::max)(width, (std::max)(outputWidth, sceneWidth));
    const UINT depthHeight = (std::max)(height, (std::max)(outputHeight, sceneHeight));
    D3D12_RESOURCE_DESC depthDesc{};
    depthDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    depthDesc.Width = depthWidth;
    depthDesc.Height = depthHeight;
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
    hr = m_Device->CreateCommittedResource(&heapProps, D3D12_HEAP_FLAG_NONE, &depthDesc,
                                           D3D12FixBufferState(&heapProps, &depthDesc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clearValue,
                                           IID_PPV_ARGS(&m_DepthStencilBuffer));
    if (FAILED(hr))
    {
        WriteGraphicsLog("ERROR: Resize CreateCommittedResource(Depth) failed\n");
        return;
    }

    D3D12_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
    dsvDesc.Format = DXGI_FORMAT_D32_FLOAT;
    dsvDesc.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    m_Device->CreateDepthStencilView(m_DepthStencilBuffer.Get(), &dsvDesc,
                                     m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    dsvDesc.Flags = D3D12_DSV_FLAG_READ_ONLY_DEPTH;
    m_Device->CreateDepthStencilView(
        m_DepthStencilBuffer.Get(), &dsvDesc,
        CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), g_kFULL_DEPTH_READ_DSV_INDEX,
                                      m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV)));
    m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;

    // リサイズで深度リソースが置き換わるため、シェーダービューも更新する。
    // ネイティブジオメトリの第2パスで、Hi-Z がこの記述子を読む。
    D3D12_SHADER_RESOURCE_VIEW_DESC depthSrvDesc{};
    depthSrvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;
    depthSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    depthSrvDesc.Texture2D.MipLevels = 1;
    const UINT srvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    m_Device->CreateShaderResourceView(m_DepthStencilBuffer.Get(), &depthSrvDesc,
                                       CD3DX12_CPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetCPUDescriptorHandleForHeapStart(),
                                                                     g_kDEPTH_SRV_INDEX, srvIncrement));

    m_Width = width;
    m_Height = height;
    m_OutputWidth = outputWidth;
    m_OutputHeight = outputHeight;
    m_SceneWidth = sceneWidth;
    m_SceneHeight = sceneHeight;

    m_Viewport = CD3DX12_VIEWPORT(0.0f, 0.0f, (float)m_SceneWidth, (float)m_SceneHeight);
    m_ScissorRect = CD3DX12_RECT(0, 0, m_SceneWidth, m_SceneHeight);
    m_FullViewport = CD3DX12_VIEWPORT(0.0f, 0.0f, (float)m_OutputWidth, (float)m_OutputHeight);
    m_FullScissorRect = CD3DX12_RECT(0, 0, m_OutputWidth, m_OutputHeight);

    RenderTargets::CreateSceneRenderTarget();
}

void RenderConfiguration::ApplyPendingRenderMode()
{
    m_PendingRenderMode = RenderMode::DEFERRED;
    if (!m_HasPendingRenderMode || m_RenderMode == m_PendingRenderMode)
    {
        m_HasPendingRenderMode = false;
        m_RenderMode = RenderMode::DEFERRED;
        return;
    }

    if (m_CommandQueue && !GraphicsDevice::WaitForGpuIdle())
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    m_RenderMode = m_PendingRenderMode;
    m_HasPendingRenderMode = false;

    for (EntityID entity : World::GetView<ShaderComponent>())
    {
        ComponentManager::GetComponent<ShaderComponent>(entity).Pso.Reset();
    }
    PsoManager::ClearScenePipelineCache();

    if (m_Device && m_SceneWidth > 0 && m_SceneHeight > 0)
    {
        RenderTargets::CreateSceneRenderTarget();
    }
}

void RenderConfiguration::SetRenderMode(RenderMode mode)
{
    (void)mode;
    if (GetRequestedRenderMode() == RenderMode::DEFERRED)
    {
        return;
    }

    m_PendingRenderMode = RenderMode::DEFERRED;
    m_HasPendingRenderMode = true;
}

void RenderConfiguration::InvalidateScenePipelineCache()
{
    PsoManager::ClearScenePipelineCache();
    for (EntityID entity : World::GetView<ShaderComponent>())
    {
        ComponentManager::GetComponent<ShaderComponent>(entity).Pso.Reset();
    }
}

void RenderConfiguration::SetHdr(bool enabled)
{
    DXGI_FORMAT targetFormat;
    if (enabled)
    {
        targetFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    else
    {
        targetFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    if (m_SceneColorFormat == targetFormat)
    {
        return;
    }
    m_PendingHdr = enabled;
    m_HasPendingHdr = true;
}

float RenderConfiguration::GetMinimumResolutionScale()
{
    return RendererSettings::GetUpscaleMode() == UpscaleMode::Tsr ? 0.15f : 0.20f;
}

void RenderConfiguration::SetResolutionScale(float scale)
{
    const float clampedScale = clamp(scale, GetMinimumResolutionScale(), 1.0f);
    if (fabsf(GetResolutionScale() - clampedScale) < 0.0001f)
    {
        return;
    }
    m_PendingResolutionScale = clampedScale;
    m_HasPendingResolutionScale = true;
}

void RenderConfiguration::ApplyPendingResolutionScale()
{
    const float minimumScale = GetMinimumResolutionScale();
    if (GetResolutionScale() < minimumScale)
    {
        SetResolutionScale(minimumScale);
    }

    float targetScale = m_ResolutionScale;
    if (m_HasPendingResolutionScale)
    {
        targetScale = m_PendingResolutionScale;
    }

    if (m_Width == 0 || m_Height == 0)
    {
        m_ResolutionScale = targetScale;
        m_HasPendingResolutionScale = false;
        return;
    }

    const UINT outputWidth = TemporalUpscaler::ResolveOutputWidth(m_Width);
    const UINT outputHeight = TemporalUpscaler::ResolveOutputHeight(m_Height);
    const UINT sceneWidth = max((UINT)roundf(outputWidth * targetScale), 1u);
    const UINT sceneHeight = max((UINT)roundf(outputHeight * targetScale), 1u);
    const bool outputChanged = outputWidth != m_OutputWidth || outputHeight != m_OutputHeight;
    const bool sceneChanged = sceneWidth != m_SceneWidth || sceneHeight != m_SceneHeight;
    if (!outputChanged && !sceneChanged)
    {
        m_ResolutionScale = targetScale;
        m_HasPendingResolutionScale = false;
        return;
    }

    if (m_CommandQueue && !GraphicsDevice::WaitForGpuIdle())
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    m_ResolutionScale = targetScale;
    m_HasPendingResolutionScale = false;
    m_OutputWidth = outputWidth;
    m_OutputHeight = outputHeight;
    m_SceneWidth = sceneWidth;
    m_SceneHeight = sceneHeight;
    m_Viewport = CD3DX12_VIEWPORT(0.0f, 0.0f, (float)m_SceneWidth, (float)m_SceneHeight);
    m_ScissorRect = CD3DX12_RECT(0, 0, m_SceneWidth, m_SceneHeight);
    m_FullViewport = CD3DX12_VIEWPORT(0.0f, 0.0f, (float)m_OutputWidth, (float)m_OutputHeight);
    m_FullScissorRect = CD3DX12_RECT(0, 0, m_OutputWidth, m_OutputHeight);

    const UINT depthWidth = (std::max)(m_Width, (std::max)(m_OutputWidth, m_SceneWidth));
    const UINT depthHeight = (std::max)(m_Height, (std::max)(m_OutputHeight, m_SceneHeight));
    RenderTargets::EnsureDepthBufferSize(depthWidth, depthHeight);
    RenderTargets::CreateSceneRenderTarget();
}

void RenderConfiguration::ApplyPendingHdr()
{
    DXGI_FORMAT requestedFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (m_PendingHdr)
    {
        requestedFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    if (!m_HasPendingHdr || m_SceneColorFormat == requestedFormat)
    {
        m_HasPendingHdr = false;
        return;
    }

    if (m_CommandQueue && !GraphicsDevice::WaitForGpuIdle())
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    if (m_PendingHdr)
    {
        m_SceneColorFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;
    }
    else
    {
        m_SceneColorFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    }
    m_HasPendingHdr = false;

    PsoManager::ClearScenePipelineCache();
    m_PostProcessPsoMap.clear();
    PostProcessMaterial::Reset();
    m_DeferredLightingPso.Reset();
    m_DeferredLightingRasterPso.Reset();
    m_AtmospherePso.Reset();

    for (EntityID entity : World::GetView<ShaderComponent>())
    {
        ComponentManager::GetComponent<ShaderComponent>(entity).Pso.Reset();
    }

    if (m_Device && m_SceneWidth > 0 && m_SceneHeight > 0)
    {
        RenderTargets::CreateSceneRenderTarget();
    }

    PsoManager::CreatePostProcessPipelines();
    PsoManager::CreateDeferredLightingPipeline();
    PsoManager::CreateAtmospherePso();

    m_UpscaleBilateralPso.Reset();
    PsoManager::CreateUpscalePso();
    m_UpscaleDepthPso.Reset();
    PsoManager::CreateUpscaleDepthPso();
    m_VelocityPso.Reset();
    PsoManager::CreateVelocityPso();
    m_VelocityGeometryPso.Reset();
    PsoManager::CreateVelocityGeometryPso();

    m_FxaaPso.Reset();
    m_TaaBlendPso.Reset();
    PsoManager::CreateAaPsos();
}

