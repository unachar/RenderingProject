#include "pch.h"
#include "noisecachebindings.h"
#include "renderprofiler.h"
#include "megalights.h"
#include "transparencyeffects.h"
#include "envflags.h"
#include "transmittanceshadows.h"
#include "scenepasses.h"
#include "systemmanager.h"
#include "renderframe.h"
#include "lightingresources.h"
#include "materialbindings.h"
#include "materialmanager.h"
#include "materialsystem.h"
#include "componentmanager.h"
#include "editorvisibility.h"
#include "world.h"
#include "psomanager.h"
#include "texturemanager.h"
#include "renderersettings.h"
#include "visibilitybuffer.h"
#include "occlusionculling.h"
#include "postprocesspass.h"
#include "raytracing.h"
#include "cloud/cloudrenderer.h"
#include "screenspaceeffects.h"
#include "graphicslog.h"
#include "gpumemorybudget.h"
#include "mekakure.h"
#include "persistentpsocache.h"
#include "camera.h"
#include "projectmanager.h"
#include "gpudriven/gpudrivenvalidation.h"
#include "rendering/field/fieldpreviewdepth.h"
#include "rendering/field/fieldpreviewresourcesd3d12.h"
#include "rendering/field/planetchunkstream.h"
#include "postprocesspass.h"
#include "proceduralscene.h"

#include <bit>
#include <cstring>
#include <memory>

namespace
{
    bool g_VelocityDepthReadActive = false;

    // The first 16 root constants are column-major. In mul(clip, matrix),
    // row 2 alone carries sampled depth into the clip X/Y/W used for motion.
    bool IsVelocityDepthIndependent(const float (&constants)[20])
    {
        constexpr uint32_t magnitude = 0x7fffffffu;
        const uint32_t depthTerms = std::bit_cast<uint32_t>(constants[2]) |
                                    std::bit_cast<uint32_t>(constants[6]) |
                                    std::bit_cast<uint32_t>(constants[14]);
        if ((depthTerms & magnitude) != 0u)
            return false;
        for (UINT i = 0; i < 16; ++i)
            if ((std::bit_cast<uint32_t>(constants[i]) & magnitude) >= 0x7f800000u)
                return false;
        return true;
    }

    ComPtr<ID3D12Resource> g_StationaryShadowDepth, g_StationaryShadowOwner;
    ComPtr<ID3D12DescriptorHeap> g_StationaryShadowDsv, g_StationaryShadowSrv;
    ComPtr<ID3D12RootSignature> g_ShadowCopyRoot;
    ComPtr<ID3D12PipelineState> g_ShadowCopyPso;
    namespace FieldDraw = UnifiedField::FieldPreviewDrawD3D12;
    namespace FieldPreview = UnifiedField::FieldPreviewResourcesD3D12;
    namespace FieldDepth = UnifiedField::FieldPreviewDepth;
    std::unique_ptr<FieldPreview::Owner> g_FieldSpherePreview;
    std::unique_ptr<UnifiedField::PlanetChunkStream::Stream> g_PlanetChunks;
} // 名前空間

void ScenePasses::ReleaseStaticShadowCache()
{
    g_StationaryShadowDepth.Reset();
    g_StationaryShadowOwner.Reset();
    g_StationaryShadowDsv.Reset();
    g_StationaryShadowSrv.Reset();
    g_ShadowCopyRoot.Reset();
    g_ShadowCopyPso.Reset();
    LightingResources::SetStaticShadowCacheAvailable(false);
}

bool ScenePasses::PrepareStaticShadowCache()
{
    if (!m_Device || !m_ShadowDepthBuffer || GetShadowMapSize() != g_kSHADOW_MAP_SIZE ||
        IsShadowReferenceDrawEnabled() ||
        RendererSettings::GetShadowMapMethod() != ShadowMapMethod::VirtualShadowMap ||
        Raytracing::UsesRaytracedShadows())
    {
        if (g_StationaryShadowDepth && GpuMemoryBudget::Options.Enabled && GpuMemoryBudget::Options.ReleaseInactive &&
            GraphicsDevice::WaitForGpuIdle())
        {
            ReleaseStaticShadowCache();
        }
        LightingResources::SetStaticShadowCacheAvailable(false);
        return false;
    }
    if (g_StationaryShadowDepth && g_StationaryShadowOwner.Get() == m_ShadowDepthBuffer.Get())
    {
        LightingResources::SetStaticShadowCacheAvailable(true);
        return true;
    }
    ReleaseStaticShadowCache();
    auto create = [&]() {
        const auto description = m_ShadowDepthBuffer->GetDesc();
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        D3D12_CLEAR_VALUE clear{};
        clear.Format = DXGI_FORMAT_D32_FLOAT;
        clear.DepthStencil.Depth = 1;
        if (FAILED(m_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &description,
                                                     D3D12FixBufferState(&heap, &description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE), &clear,
                                                     IID_PPV_ARGS(&g_StationaryShadowDepth))))
        {
            return false;
        }
        g_StationaryShadowDepth->SetName(L"Stationary VSM Depth Cache");
        D3D12_DESCRIPTOR_HEAP_DESC descriptors{};
        descriptors.Type = D3D12_DESCRIPTOR_HEAP_TYPE_DSV;
        descriptors.NumDescriptors = description.DepthOrArraySize;
        if (FAILED(m_Device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&g_StationaryShadowDsv))))
        {
            return false;
        }
        for (UINT layer = 0; layer < description.DepthOrArraySize; ++layer)
        {
            D3D12_DEPTH_STENCIL_VIEW_DESC view{};
            view.Format = DXGI_FORMAT_D32_FLOAT;
            view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2DARRAY;
            view.Texture2DArray.FirstArraySlice = layer;
            view.Texture2DArray.ArraySize = 1;
            m_Device->CreateDepthStencilView(
                g_StationaryShadowDepth.Get(), &view,
                CD3DX12_CPU_DESCRIPTOR_HANDLE(
                    g_StationaryShadowDsv->GetCPUDescriptorHandleForHeapStart(), layer,
                    m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV)));
        }
        descriptors.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        descriptors.NumDescriptors = 1;
        descriptors.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(m_Device->CreateDescriptorHeap(&descriptors, IID_PPV_ARGS(&g_StationaryShadowSrv))))
        {
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = DXGI_FORMAT_R32_FLOAT;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2DArray.ArraySize = description.DepthOrArraySize;
        srv.Texture2DArray.MipLevels = 1;
        m_Device->CreateShaderResourceView(g_StationaryShadowDepth.Get(), &srv,
                                           g_StationaryShadowSrv->GetCPUDescriptorHandleForHeapStart());
        CD3DX12_DESCRIPTOR_RANGE range;
        range.Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 0);
        CD3DX12_ROOT_PARAMETER parameters[2];
        parameters[0].InitAsDescriptorTable(1, &range);
        parameters[1].InitAsConstants(1, 0);
        CD3DX12_ROOT_SIGNATURE_DESC root(2, parameters);
        ComPtr<ID3DBlob> serialized, errors, vs, ps;
        if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors)) ||
            FAILED(PersistentPsoCache::CreateRootSignature(m_Device, 0, serialized->GetBufferPointer(), serialized->GetBufferSize(),
                                                 IID_PPV_ARGS(&g_ShadowCopyRoot))) ||
            FAILED(D3DReadFileToBlob(L"shader/hlsl/build/ShadowCacheCopyVS.cso", &vs)) ||
            FAILED(D3DReadFileToBlob(L"shader/hlsl/build/ShadowCacheCopyPS.cso", &ps)))
        {
            return false;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = g_ShadowCopyRoot.Get();
        pso.VS = CD3DX12_SHADER_BYTECODE(vs.Get());
        pso.PS = CD3DX12_SHADER_BYTECODE(ps.Get());
        pso.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        pso.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        pso.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        pso.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        pso.DepthStencilState.DepthFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        pso.DSVFormat = DXGI_FORMAT_D32_FLOAT;
        pso.SampleMask = UINT_MAX;
        pso.SampleDesc.Count = 1;
        pso.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        return SUCCEEDED(PersistentPsoCache::Graphics(m_Device.Get(), pso, g_ShadowCopyPso));
    };
    if (!create())
    {
        ReleaseStaticShadowCache();
        WriteGraphicsLog("Stationary VSM cache unavailable; using complete page redraw\n");
        return false;
    }
    g_StationaryShadowOwner = m_ShadowDepthBuffer;
    LightingResources::SetStaticShadowCacheAvailable(true);
    return true;
}

void ScenePasses::EndStaticShadowPass(UINT stationarySlice)
{
    auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(g_StationaryShadowDepth.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, stationarySlice);
    m_CommandList->ResourceBarrier(1, &barrier);
}

bool ScenePasses::RestoreStaticShadowDepth(UINT index)
{
    if (!g_StationaryShadowDepth || !BeginShadowPass(index, true))
    {
        return false;
    }
    UINT layer;
    D3D12_VIEWPORT viewport;
    D3D12_RECT scissor;
    bool clear;
    if (!LightingResources::GetShadowPassInfo(index, layer, viewport, scissor, clear))
    {
        return false;
    }
    ID3D12DescriptorHeap* heaps[] = {g_StationaryShadowSrv.Get()};
    m_CommandList->SetDescriptorHeaps(1, heaps);
    m_CommandList->SetGraphicsRootSignature(g_ShadowCopyRoot.Get());
    m_CommandList->SetPipelineState(g_ShadowCopyPso.Get());
    m_CommandList->SetGraphicsRootDescriptorTable(0, g_StationaryShadowSrv->GetGPUDescriptorHandleForHeapStart());
    m_CommandList->SetGraphicsRoot32BitConstant(1, layer, 0);
    m_CommandList->DrawInstanced(3, 1, 0, 0);
    heaps[0] = m_CbvHeap.Get();
    m_CommandList->SetDescriptorHeaps(1, heaps);
    return true;
}

void ScenePasses::BeginPass(ID3D12RootSignature* rootSignature, D3D_PRIMITIVE_TOPOLOGY topology)
{
    if (!m_CommandList)
    {
        return;
    }
    {
        // 内訳の計測（フレーム最初の呼び出しだけ重い：ライトの収集と影のキャッシュ再構築）
        RenderProfiler::ScopedEvent profile("BeginPass: Light Constants", m_CommandList.Get());
        LightingResources::UpdateLightConstantBuffer(1.35f);
    }
    {
        RenderProfiler::ScopedEvent profile("BeginPass: Shadow Constants", m_CommandList.Get());
        LightingResources::UpdateShadowConstantBuffer();
    }
    // Directly indexed root signatures require the resource heap to be set first.
    ID3D12DescriptorHeap* resourceHeap = m_CbvHeap.Get();
    m_CommandList->SetDescriptorHeaps(1, &resourceHeap);
    m_CommandList->SetGraphicsRootSignature(rootSignature);
    NoiseCacheBindings::BindMain(m_CommandList.Get());
    Raytracing::BindLighting(m_CommandList.Get(), 16, 17);
    Raytracing::BindGlass(m_CommandList.Get());
    if (m_LightConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(2, LightingResources::GetCurrentLightConstantBufferAddress());
    }
    if (m_PBRConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(3, MaterialBindings::GetPBRConstantBufferAddress());
    }
    if (m_ShadowDepthBuffer)
    {
        CD3DX12_GPU_DESCRIPTOR_HANDLE shadowSrvHandle(m_CbvHeap->GetGPUDescriptorHandleForHeapStart(),
                                                      RendererState::g_kSHADOW_SRV_INDEX, m_CbvIncrementSize);
        m_CommandList->SetGraphicsRootDescriptorTable(4, shadowSrvHandle);
    }
    if (m_ShadowConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(5, LightingResources::GetCurrentShadowConstantBufferAddress());
    }
    int environmentSrvIndex = m_EnvironmentTextureSrvIndex;
    if (environmentSrvIndex < 0)
    {
        environmentSrvIndex = TextureManager::GetDefaultTextureIndex();
    }
    CD3DX12_GPU_DESCRIPTOR_HANDLE environmentSrvHandle(m_CbvHeap->GetGPUDescriptorHandleForHeapStart(),
                                                       environmentSrvIndex, m_CbvIncrementSize);
    m_CommandList->SetGraphicsRootDescriptorTable(7, environmentSrvHandle);
    m_CommandList->SetGraphicsRootDescriptorTable(19, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::BASE_COLOR)]);
    m_CommandList->SetGraphicsRootDescriptorTable(20, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::DEPTH)]);
    int monitorIndex = m_MonitorTextureSrvIndex;
    if (monitorIndex < 0)
    {
        monitorIndex = TextureManager::GetDefaultTextureIndex();
    }
    m_CommandList->SetGraphicsRootDescriptorTable(
        21, CD3DX12_GPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetGPUDescriptorHandleForHeapStart(), monitorIndex,
                                          m_CbvIncrementSize));
    m_CommandList->SetGraphicsRootDescriptorTable(22, Raytracing::GetResultSrv());
    m_CommandList->SetGraphicsRootDescriptorTable(23, Raytracing::GetReflectionSrv());
    if (m_PostProcessConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(26, m_PostProcessConstantBuffer->GetGPUVirtualAddress() +
                                                                 GetPostProcessFrameOffset());
    }
    CloudRenderer::BindForwardLighting(m_CommandList.Get(), m_FrameIndex);
    m_CommandList->SetGraphicsRootDescriptorTable(28, ScreenSpaceEffects::GetAoSrv());
    m_CommandList->SetGraphicsRootDescriptorTable(
        29, (Raytracing::IsGiActive() ? Raytracing::GetGiSrv() : ScreenSpaceEffects::GetGiSrv()));
    m_CommandList->SetGraphicsRootDescriptorTable(30, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::ATMOSPHERE)]);
    TransmittanceShadows::BindLighting(m_CommandList.Get(), 31, 32);
    if (m_TransparentSceneCopy)
    {
        m_CommandList->SetGraphicsRootDescriptorTable(8, m_TransparentSceneSrvHandle);
    }
    const D3D12_GPU_VIRTUAL_ADDRESS lightTileAddress = LightingResources::GetCurrentLightTileIndexBufferAddress();
    if (lightTileAddress != 0)
    {
        m_CommandList->SetGraphicsRootShaderResourceView(10, lightTileAddress);
    }
    // MegaLights M7：Forward / 半透明のグリッドとライトのテクスチャ
    MegaLights::BindForward(m_CommandList.Get(), 34, 35,
                            CD3DX12_GPU_DESCRIPTOR_HANDLE(m_CbvHeap->GetGPUDescriptorHandleForHeapStart(),
                                                          RendererState::g_kTEXTURE_SRV_START_INDEX,
                                                          m_CbvIncrementSize));
    m_CommandList->IASetPrimitiveTopology(topology);
}

void ScenePasses::BeginSpritePass()
{
    BeginPass(m_RootSignature.Get(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void ScenePasses::BeginModelPass(ID3D12RootSignature* overrideRoot)
{
    BeginPass(overrideRoot ? overrideRoot : m_ModelRootSignature.Get(), D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

void ScenePasses::BeginLinePass()
{
    BeginPass(m_ModelRootSignature.Get(), D3D_PRIMITIVE_TOPOLOGY_LINELIST);
}

bool ScenePasses::BeginShadowPass(UINT shadowIndex, bool preserveDepth, UINT* stationarySlice)
{
    if (!m_CommandList || !m_ShadowDepthBuffer || !m_DsvHeap || shadowIndex >= LightingResources::GetShadowLightCount())
    {
        return false;
    }
    LightingResources::SetCurrentShadowPassIndex(shadowIndex);
    LightingResources::UpdateShadowConstantBuffer();
    UINT shadowLayer = 0;
    D3D12_VIEWPORT shadowViewport{};
    D3D12_RECT shadowScissor{};
    bool clearShadowLayer = true;
    if (!LightingResources::GetShadowPassInfo(shadowIndex, shadowLayer, shadowViewport, shadowScissor,
                                              clearShadowLayer))
    {
        return false;
    }
    if (shadowLayer >= m_ShadowDepthBuffer->GetDesc().DepthOrArraySize ||
        (stationarySlice &&
         (!g_StationaryShadowDepth || !g_StationaryShadowDsv || g_StationaryShadowOwner.Get() != m_ShadowDepthBuffer.Get() ||
          shadowLayer >= g_StationaryShadowDepth->GetDesc().DepthOrArraySize)))
    {
        return false;
    }
    const UINT dsvIncrement = m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV);
    CD3DX12_CPU_DESCRIPTOR_HANDLE shadowDsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), 1 + shadowLayer,
                                                  dsvIncrement);
    if (stationarySlice)
    {
        // The DSV selects mip 0 of one layer of the single-mip, single-plane R32 atlas.
        // Return that same subresource to SRV state before the full-array cache copy reads it.
        *stationarySlice = shadowLayer;
        auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(g_StationaryShadowDepth.Get(),
                                                            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                            D3D12_RESOURCE_STATE_DEPTH_WRITE, *stationarySlice);
        m_CommandList->ResourceBarrier(1, &barrier);
        shadowDsvHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(g_StationaryShadowDsv->GetCPUDescriptorHandleForHeapStart(),
                                                        shadowLayer, dsvIncrement);
    }
    m_CommandList->RSSetViewports(1, &shadowViewport);
    m_CommandList->RSSetScissorRects(1, &shadowScissor);
    if (!preserveDepth && clearShadowLayer)
    {
        m_CommandList->ClearDepthStencilView(shadowDsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
    }
    else if (!preserveDepth)
    {

        m_CommandList->ClearDepthStencilView(shadowDsvHandle, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 1, &shadowScissor);
    }
    m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, &shadowDsvHandle);
    ID3D12DescriptorHeap* resourceHeap = m_CbvHeap.Get();
    m_CommandList->SetDescriptorHeaps(1, &resourceHeap);
    m_CommandList->SetGraphicsRootSignature(m_ModelRootSignature.Get());
    NoiseCacheBindings::BindMain(m_CommandList.Get());
    if (m_ShadowConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(
            5, LightingResources::GetShadowConstantBufferAddress(shadowIndex));
    }
    m_CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    return true;
}

void ScenePasses::EndShadowPass() {}

void ScenePasses::EndShadowPassBatch()
{
    if (!m_CommandList || !m_ShadowDepthBuffer)
    {
        return;
    }
    m_CommandList->RSSetViewports(1, &m_Viewport);
    m_CommandList->RSSetScissorRects(1, &m_ScissorRect);
}

ID3D12Resource* ScenePasses::SceneDepthForReadback(D3D12_RESOURCE_STATES& state)
{
    if (m_UseLowResDepth && m_LowResDepthBuffer)
    {
        state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        return m_LowResDepthBuffer.Get();
    }
    state = m_DepthStencilState;
    return m_DepthStencilBuffer.Get();
}

void ScenePasses::BeginEditorSceneOverlayPass()
{
    if (!m_CommandList || !GetRenderTarget(RenderTargetType::EditorScene) || !m_DsvHeap)
    {
        return;
    }

    D3D12_RESOURCE_BARRIER barriers[2]{};
    UINT barrierCount = 0;
    barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
        GetRenderTarget(RenderTargetType::EditorScene).Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_RENDER_TARGET);

    if (m_DepthStencilState != D3D12_RESOURCE_STATE_DEPTH_WRITE)
    {
        barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(m_DepthStencilBuffer.Get(), m_DepthStencilState,
                                                                        D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_DepthStencilState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }

    m_CommandList->ResourceBarrier(barrierCount, barriers);
    m_IsDeferredGeometryPass = false;
    m_IsSceneColorForwardPass = true;

    CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    if (m_UseLowResDepth)
    {
        m_CommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);

        ID3D12PipelineState* depthPso = PsoManager::GetUpscaleDepthPso();
        if (depthPso && m_UpscaleRootSignature)
        {
            m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, &dsvHandle);
            m_CommandList->SetPipelineState(depthPso);
            m_CommandList->SetGraphicsRootSignature(m_UpscaleRootSignature.Get());
            RenderFrame::SetDescriptorHeap();
            m_CommandList->SetGraphicsRootDescriptorTable(0, GetRenderTargetSrvHandle(RenderTargetType::Scene));
            m_CommandList->SetGraphicsRootDescriptorTable(1,
                                                          m_GBufferSrvHandles[static_cast<UINT>(GBufferType::DEPTH)]);
            if (m_PostProcessConstantBuffer)
            {
                m_CommandList->SetGraphicsRootConstantBufferView(
                    2, m_PostProcessConstantBuffer->GetGPUVirtualAddress() + GetPostProcessFrameOffset());
            }
            m_CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            m_CommandList->DrawInstanced(3, 1, 0, 0);
        }
    }
    m_CommandList->OMSetRenderTargets(1, &GetRenderTargetRtvHandle(RenderTargetType::EditorScene), FALSE, &dsvHandle);

    m_CommandList->RSSetViewports(1, &m_FullViewport);
    m_CommandList->RSSetScissorRects(1, &m_FullScissorRect);
}

void ScenePasses::DrawForwardPlusTransparency()
{
    RenderProfiler::ScopedEvent profile("Forward+ Transparency", m_CommandList.Get());

    bool hasTransparentObjects = false;
    bool hasRefractiveObjects = false;
    auto includeTransparent = [&](const MaterialComponent& material) {
        hasTransparentObjects = true;
        // A graph can supply transmission per pixel, even when the scalar is zero.
        hasRefractiveObjects = material.Transmission > 0.001f || material.GraphProgramID >= 0;
    };

    // Resolve each shared asset once per scan when possible. Exact keys make collisions
    // harmless, and no state survives edits, visibility changes or a new frame.
    std::array<AssetHandle, 64> checkedAssets{};
    for (EntityID entity : World::GetView<MaterialComponent>())
    {
        if (EditorVisibility::IsHidden(entity))
        {
            continue;
        }
        const bool hasModel = ComponentManager::HasComponent<StaticModelComponent>(entity) ||
                              ComponentManager::HasComponent<AnimationModelComponent>(entity);
        if (!hasModel && !ComponentManager::HasComponent<MeshComponent>(entity) &&
            !(ComponentManager::HasComponent<SpriteComponent>(entity) &&
              ComponentManager::GetComponentUnchecked<SpriteComponent>(entity).Is3D))
        {
            continue;
        }
        const auto& source = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
        const auto& slots = source.MaterialSlots;
        // Mesh and 3D sprite draws consume only the first binding.
        const size_t slotCount = hasModel ? slots.size() : (std::min)(size_t(1), slots.size());
        bool usesLegacy = slots.empty();
        for (size_t slot = 0; slot < slotCount; ++slot)
        {
            const AssetHandle handle = slots[slot];
            if (!handle)
            {
                usesLegacy = true;
                continue;
            }
            auto& checked = checkedAssets[handle % checkedAssets.size()];
            if (checked == handle)
            {
                continue;
            }
            checked = handle;
            const auto& resolved = MaterialManager::Resolve(source, slot);
            if (MaterialSystem::IsTransparentMaterial(resolved))
            {
                includeTransparent(resolved);
                if (hasRefractiveObjects)
                {
                    break;
                }
            }
        }
        // Zero handles and unassigned trailing submeshes resolve to the entity's
        // own material, never to a shared asset. Only query the model when needed.
        if (!hasRefractiveObjects && (usesLegacy || hasModel) && MaterialSystem::IsTransparentMaterial(source) &&
            (usesLegacy || MaterialManager::SlotCount(entity) > slotCount))
        {
            includeTransparent(source);
        }
        if (hasRefractiveObjects)
        {
            break;
        }
    }

    const bool hasMekakureTargets = Mekakure::HasActiveTargets();
    if (!hasTransparentObjects && !hasMekakureTargets)
    {
        // 半透明・メカクレのどちらも無いフレームは、不透明シーンのコピー・OIT クリア／合成・
        // 深度バリア往復・各システム走査を丸ごとスキップする。
        TransparencyEffects::MarkSkippedFrame();
        return;
    }

    // 屈折しない半透明も、反射ヒットと透過影の評価に頂点・インデックスを読む。
    const bool needGlassRead = hasRefractiveObjects || hasMekakureTargets ||
        (hasTransparentObjects && (Raytracing::ReflectionsRequested() || Raytracing::UsesMaterialRayShadows()));
    BeginHdrTransparentPass(hasTransparentObjects, hasRefractiveObjects, needGlassRead);
    if (hasTransparentObjects)
    {
        SystemManager::DrawSystem(RenderPass::TransparentScene, false);
    }
    EndHdrTransparentPass(hasMekakureTargets, needGlassRead);
}

void ScenePasses::BeginHdrTransparentPass(bool drawTransparentObjects, bool needRefractionCopy, bool needGlassRead)
{
    if (needRefractionCopy)
    {
        RenderTargets::ActivateTransparentCopy(m_CommandList.Get());
    }
    if (needGlassRead)
    {
        Raytracing::BeginGlassRead(m_CommandList.Get());
    }
    m_UseLowResDepth = m_RenderMode == RenderMode::DEFERRED && m_LowResDepthBuffer != nullptr;
    ID3D12Resource* depth = m_DepthStencilBuffer.Get();
    D3D12_RESOURCE_STATES depthState = m_DepthStencilState;
    if (m_UseLowResDepth)
    {
        depth = m_LowResDepthBuffer.Get();
        depthState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    const D3D12_RESOURCE_STATES depthReadSrvState = static_cast<D3D12_RESOURCE_STATES>(
        D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (depthState != depthReadSrvState)
    {
        auto depthBarrier = CD3DX12_RESOURCE_BARRIER::Transition(depth, depthState, depthReadSrvState);
        m_CommandList->ResourceBarrier(1, &depthBarrier);
    }
    if (!m_UseLowResDepth)
    {
        m_DepthStencilState = depthReadSrvState;
    }
    UINT depthIndex = g_kFULL_DEPTH_READ_DSV_INDEX;
    if (m_UseLowResDepth)
    {
        depthIndex = g_kLOW_DEPTH_READ_DSV_INDEX;
    }
    CD3DX12_CPU_DESCRIPTOR_HANDLE dsv(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), depthIndex,
                                      m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV));
    m_IsDeferredGeometryPass = false;
    m_IsSceneColorForwardPass = true;
    // Deferred leaves the scene bound as a render target. Forward ends the
    // opaque pass as an SRV; transition only after finding work to submit.
    const auto sceneState = m_RenderMode == RenderMode::DEFERRED ? D3D12_RESOURCE_STATE_RENDER_TARGET
                                                                : D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    const bool oitBound = TransparencyEffects::BeginTransparentPass(
        m_CommandList.Get(), GetRenderTarget(RenderTargetType::Scene).Get(),
        GetRenderTargetRtvHandle(RenderTargetType::Scene), needRefractionCopy ? m_TransparentSceneCopy.Get() : nullptr,
        dsv, sceneState, drawTransparentObjects);
    if (!oitBound)
    {
        m_CommandList->OMSetRenderTargets(1, &GetRenderTargetRtvHandle(RenderTargetType::Scene), FALSE, &dsv);
    }
    m_CommandList->RSSetViewports(1, &m_Viewport);
    m_CommandList->RSSetScissorRects(1, &m_ScissorRect);
}

void ScenePasses::EndHdrTransparentPass(bool runMekakure, bool glassReadActive)
{
    if (TransparencyEffects::IsOitPassActive())
    {
        TransparencyEffects::EndTransparentPass(m_CommandList.Get(), GetRenderTargetRtvHandle(RenderTargetType::Scene),
                                                m_Viewport, m_ScissorRect);
        RenderFrame::SetDescriptorHeap();
    }
    // メカクレ：半透明（OIT の合成を含む）の後、ガラス用のスキン頂点読み取りを終える前に重ねる。
    if (runMekakure)
    {
        RenderProfiler::ScopedEvent profile("Mekakure", m_CommandList.Get());
        UINT depthIndex = g_kFULL_DEPTH_READ_DSV_INDEX;
        if (m_UseLowResDepth)
        {
            depthIndex = g_kLOW_DEPTH_READ_DSV_INDEX;
        }
        CD3DX12_CPU_DESCRIPTOR_HANDLE dsv(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), depthIndex,
                                          m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV));
        Mekakure::Render(m_CommandList.Get(), GetRenderTargetRtvHandle(RenderTargetType::Scene), dsv, m_Viewport,
                         m_ScissorRect);
    }
    if (glassReadActive)
    {
        Raytracing::EndGlassRead(m_CommandList.Get());
    }
    ID3D12Resource* depth = m_DepthStencilBuffer.Get();
    if (m_UseLowResDepth)
    {
        depth = m_LowResDepthBuffer.Get();
    }
    D3D12_RESOURCE_BARRIER barriers[2];
    UINT count = 0;
    barriers[count++] = CD3DX12_RESOURCE_BARRIER::Transition(
        depth,
        static_cast<D3D12_RESOURCE_STATES>(D3D12_RESOURCE_STATE_DEPTH_READ |
                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE),
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    if (m_RenderMode != RenderMode::DEFERRED)
    {
        barriers[count++] = CD3DX12_RESOURCE_BARRIER::Transition(GetRenderTarget(RenderTargetType::Scene).Get(),
                                                                 D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    m_CommandList->ResourceBarrier(count, barriers);
    if (!m_UseLowResDepth)
    {
        m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    }
    m_IsSceneColorForwardPass = false;
}

void ScenePasses::EndEditorSceneOverlayPass()
{
    if (!m_CommandList || !GetRenderTarget(RenderTargetType::EditorScene))
    {
        return;
    }

    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0] = CD3DX12_RESOURCE_BARRIER::Transition(GetRenderTarget(RenderTargetType::EditorScene).Get(),
                                                       D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    barriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(m_DepthStencilBuffer.Get(), m_DepthStencilState,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m_CommandList->ResourceBarrier(2, barriers);
    m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    m_IsSceneColorForwardPass = false;
}

void ScenePasses::BeginScenePass()
{
    if (!GetRenderTarget(RenderTargetType::Scene))
    {
        return;
    }
    OcclusionCulling::BeginPhaseOne();
    m_IsSceneColorForwardPass = true;
    m_UseLowResDepth = false;

    D3D12_RESOURCE_BARRIER beginBarriers[g_kGEOMETRY_GBUFFER_COUNT + 2]{};
    UINT beginBarrierCount = 0;
    if (m_DepthStencilState != D3D12_RESOURCE_STATE_DEPTH_WRITE)
    {
        beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            m_DepthStencilBuffer.Get(), m_DepthStencilState, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        m_DepthStencilState = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }

    if (m_RenderMode == RenderMode::DEFERRED)
    {
        m_IsDeferredGeometryPass = true;
        m_UseLowResDepth = (m_LowResDepthBuffer != nullptr);
        const bool useVisibilityBuffer =
            RendererSettings::GetComputeGBufferEnabled() && VisibilityBuffer::IsAvailable();
        if (useVisibilityBuffer)
        {
            const UINT visibilityIndex = static_cast<UINT>(GBufferType::VISIBILITY);
            if (!m_GBufferTargets[visibilityIndex])
            {
                if (beginBarrierCount > 0)
                {
                    m_CommandList->ResourceBarrier(beginBarrierCount, beginBarriers);
                }
                m_IsDeferredGeometryPass = false;
                return;
            }
            beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_GBufferTargets[visibilityIndex].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_RENDER_TARGET);
            if (m_UseLowResDepth)
            {
                beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    m_LowResDepthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_DEPTH_WRITE);
            }
            m_CommandList->ResourceBarrier(beginBarrierCount, beginBarriers);
            const float clearVisibility[4] = {0.0f, 0.0f, 0.0f, 0.0f};
            m_CommandList->ClearRenderTargetView(m_GBufferRtvHandles[visibilityIndex], clearVisibility, 0, nullptr);
            CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle;
            if (m_UseLowResDepth)
            {
                dsvHandle = m_LowResDsvHandle;
            }
            else
            {
                dsvHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
            }
            m_CommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
            m_CommandList->OMSetRenderTargets(1, &m_GBufferRtvHandles[visibilityIndex], TRUE, &dsvHandle);
            return;
        }

        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            if (!m_GBufferTargets[i])
            {
                if (beginBarrierCount > 0)
                {
                    m_CommandList->ResourceBarrier(beginBarrierCount, beginBarriers);
                }
                m_IsDeferredGeometryPass = false;
                return;
            }
        }

        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_GBufferTargets[i].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_RENDER_TARGET);
        }

        if (m_UseLowResDepth)
        {
            beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_LowResDepthBuffer.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                D3D12_RESOURCE_STATE_DEPTH_WRITE);
        }

        m_CommandList->ResourceBarrier(beginBarrierCount, beginBarriers);

        CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle;
        if (m_UseLowResDepth)
        {
            dsvHandle = m_LowResDsvHandle;
        }
        else
        {
            dsvHandle = CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
        }
        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            float clearColor[4]{};
            GetGBufferClearColor(i, clearColor);
            m_CommandList->ClearRenderTargetView(m_GBufferRtvHandles[i], clearColor, 0, nullptr);
        }
        m_CommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);

        D3D12_CPU_DESCRIPTOR_HANDLE handles[g_kGEOMETRY_GBUFFER_COUNT]{};
        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            handles[i] = m_GBufferRtvHandles[i];
        }
        m_CommandList->OMSetRenderTargets(g_kGEOMETRY_GBUFFER_COUNT, handles, TRUE, &dsvHandle);
        return;
    }

    m_IsDeferredGeometryPass = false;

    beginBarriers[beginBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
        GetRenderTarget(RenderTargetType::Scene).Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_CommandList->ResourceBarrier(beginBarrierCount, beginBarriers);

    CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    m_CommandList->ClearRenderTargetView(GetRenderTargetRtvHandle(RenderTargetType::Scene), m_kSceneClearColor, 0,
                                         nullptr);
    m_CommandList->ClearDepthStencilView(dsvHandle, D3D12_CLEAR_FLAG_DEPTH, 0.0f, 0, 0, nullptr);
    m_CommandList->OMSetRenderTargets(1, &GetRenderTargetRtvHandle(RenderTargetType::Scene), TRUE, &dsvHandle);
}

bool ScenePasses::BuildOcclusionHierarchyAndBeginPhaseTwo()
{
    if (!m_CommandList || OcclusionCulling::GetPhase() != 1u)
    {
        return false;
    }
    ID3D12Resource* depth;
    if (m_UseLowResDepth)
    {
        depth = m_LowResDepthBuffer.Get();
    }
    else
    {
        depth = m_DepthStencilBuffer.Get();
    }
    if (!depth)
    {
        return false;
    }
    m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
    OcclusionCulling::BuildCurrent(m_CommandList.Get(), depth);

    CD3DX12_CPU_DESCRIPTOR_HANDLE dsv;
    if (m_UseLowResDepth)
    {
        dsv = m_LowResDsvHandle;
    }
    else
    {
        dsv = CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
    }
    const bool useVisibilityBuffer = RendererSettings::GetComputeGBufferEnabled() && VisibilityBuffer::IsAvailable();
    if (useVisibilityBuffer)
    {
        const UINT visibilityIndex = static_cast<UINT>(GBufferType::VISIBILITY);
        m_CommandList->OMSetRenderTargets(1, &m_GBufferRtvHandles[visibilityIndex], TRUE, &dsv);
    }
    else
    {
        D3D12_CPU_DESCRIPTOR_HANDLE handles[g_kGEOMETRY_GBUFFER_COUNT]{};
        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            handles[i] = m_GBufferRtvHandles[i];
        }
        m_CommandList->OMSetRenderTargets(g_kGEOMETRY_GBUFFER_COUNT, handles, TRUE, &dsv);
    }
    OcclusionCulling::BeginPhaseTwo();
    return OcclusionCulling::GetPhase() == 2u;
}

void ScenePasses::TryFieldSpherePreview()
{
    static const bool requested = ReadEnvironmentFlagOnce("DX12_UNIFIED_FIELD_SPHERE_PREVIEW");
    const bool globe = ProceduralScene::WantsGpuGlobe();
    if ((!requested && !globe) || ProjectManager::IsPlaying() || GPUDrivenValidation::IsGpuValidationRun() ||
        !m_Device || !m_CommandList || !m_DsvHeap)
        return;
    const EntityID camera = Camera::GetCameraEntity();
    if (camera == g_kINVALID_ENTITY || !ComponentManager::HasComponent<CameraComponent>(camera) ||
        ComponentManager::GetComponentUnchecked<CameraComponent>(camera).IsOrthographic)
    {
        if (globe) ProceduralScene::ReportGpuGlobe(true, false);
        return;
    }

    static_assert(g_kGEOMETRY_GBUFFER_COUNT == FieldDraw::TargetCount);
    FieldDraw::BorrowedFrame frame{};
    frame.developerEnabled = true;
    frame.device = m_Device.Get();
    frame.list = m_CommandList.Get();
    frame.viewport = m_Viewport;
    frame.scissor = m_ScissorRect;
    for (UINT i = 0; i < FieldDraw::TargetCount; ++i)
    {
        if (!m_GBufferTargets[i] || m_kDeferredRtvFormats[i] != FieldDraw::TargetFormats[i])
        {
            if (globe) ProceduralScene::ReportGpuGlobe(false, false);
            return;
        }
        frame.targets[i].resource = m_GBufferTargets[i].Get();
        frame.targets[i].handle = m_GBufferRtvHandles[i];
        frame.targets[i].view.Format = m_kDeferredRtvFormats[i];
        frame.targets[i].view.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D;
    }
    frame.depth.resource = m_UseLowResDepth ? m_LowResDepthBuffer.Get() : m_DepthStencilBuffer.Get();
    frame.depth.handle = m_UseLowResDepth
        ? static_cast<D3D12_CPU_DESCRIPTOR_HANDLE>(m_LowResDsvHandle)
        : m_DsvHeap->GetCPUDescriptorHandleForHeapStart();
    frame.depth.view.Format = FieldDraw::DepthFormat;
    frame.depth.view.ViewDimension = D3D12_DSV_DIMENSION_TEXTURE2D;
    if (!frame.depth.resource)
        return;

    XMMATRIX view, projection;
    Camera::GetCameraMatrices(camera, view, projection);
    if (globe)
    {
        if (!g_PlanetChunks)
        {
            auto stream = std::make_unique<UnifiedField::PlanetChunkStream::Stream>();
            if (stream->Initialize(frame.device))
                g_PlanetChunks = std::move(stream);
            else
                WriteGraphicsLog("Planet GPU stream initialization failed; using CPU fallback.\n");
        }
        const bool recorded = g_PlanetChunks && ComponentManager::HasComponent<TransformComponent>(camera) &&
            g_PlanetChunks->Record(frame, view, projection,
                ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position);
        ProceduralScene::ReportGpuGlobe(bool(g_PlanetChunks), recorded,
                                      recorded ? g_PlanetChunks->Statistics() : nullptr);
        if (!requested) return;
    }
    const auto rowMatrix = [](FXMMATRIX matrix) {
        XMFLOAT4X4 rows;
        XMStoreFloat4x4(&rows, matrix);
        FieldDepth::Matrix out{};
        static_assert(sizeof(out) == sizeof(rows));
        std::memcpy(out.data(), &rows, sizeof(out));
        return out;
    };
    constexpr FieldPreview::Sphere sphere{0.0f, 1.25f, 5.0f, 1.0f, 1u};
    constexpr FieldDepth::Limits limits{96.0, 128.0, 1.015625, 0.015625};
    float allowance = 0.0f;
    if (!FieldDepth::ProjectionAllowance(rowMatrix(view), rowMatrix(projection),
                                          {sphere.x, sphere.y, sphere.z}, sphere.radius, limits, allowance))
        return;

    FieldDraw::Constants constants{};
    const auto store = [](float (&dst)[16], FXMMATRIX matrix) {
        XMFLOAT4X4 transposed;
        XMStoreFloat4x4(&transposed, XMMatrixTranspose(matrix));
        static_assert(sizeof(dst) == sizeof(transposed));
        std::memcpy(dst, &transposed, sizeof(dst));
    };
    store(constants.view, view);
    store(constants.projection, projection);
    store(constants.inverseViewProjection, XMMatrixInverse(nullptr, view * projection));
    constants.viewport[0] = frame.viewport.TopLeftX;
    constants.viewport[1] = frame.viewport.TopLeftY;
    constants.viewport[2] = frame.viewport.Width;
    constants.viewport[3] = frame.viewport.Height;
    constants.albedoDepthError[0] = 0.24f; // Diagnostic material, not an authored scene asset.
    constants.albedoDepthError[1] = 0.43f;
    constants.albedoDepthError[2] = 0.72f;
    constants.albedoDepthError[3] = allowance;
    constants.materialAO[1] = 0.55f;
    constants.materialAO[2] = 0.04f;
    constants.materialAO[3] = 1.0f;
    constants.emissionAndRange[3] = static_cast<float>(limits.maxRayParameter);
    constants.shadow[0] = 0.45f;
    constants.shadow[1] = 0.06f;
    constants.shadow[2] = 1.0f;
    constants.sphereTolerance[0] = static_cast<float>(limits.maxBracketWidth);
    constants.sphereTolerance[1] = static_cast<float>(limits.rayOriginMagnitude);
    constants.sphereTolerance[2] = static_cast<float>(limits.directionComponent);
    constants.sphereProgram[1] = 1u;
    if (!g_FieldSpherePreview)
    {
        try
        {
            g_FieldSpherePreview = std::make_unique<FieldPreview::Owner>();
        }
        catch (...)
        {
            return;
        }
    }
    if (g_FieldSpherePreview->Initialize(true))
        (void)g_FieldSpherePreview->Record(frame, constants, sphere);
}

void ScenePasses::ReleaseFieldSpherePreview(bool gpuDrained)
{
    PostProcessPass::ReleasePlanetAtmosphere(gpuDrained);
    if (gpuDrained)
    {
        g_PlanetChunks.reset();
    }
    else
    {
        (void)g_PlanetChunks.release();
    }
    if (!g_FieldSpherePreview)
        return;
    if (g_FieldSpherePreview->ShutdownAfterGpuIdle(gpuDrained))
        g_FieldSpherePreview.reset();
    else
    {
        // The existing queue drain did not prove completion. In this
        // developer-only failure keep the tiny allocation alive rather
        // than free objects that a submitted command list could still read.
        WriteGraphicsLog("Field Preview: GPU drain was not confirmed; keeping debug resources alive.\n");
        (void)g_FieldSpherePreview.release();
    }
}

void ScenePasses::EndScenePass()
{
    if (!GetRenderTarget(RenderTargetType::Scene))
    {
        return;
    }
    OcclusionCulling::EndFrame();

    if (m_RenderMode == RenderMode::DEFERRED)
    {
        const bool useVisibilityBuffer =
            RendererSettings::GetComputeGBufferEnabled() && VisibilityBuffer::IsAvailable();
        if (useVisibilityBuffer)
        {
            const UINT visibilityIndex = static_cast<UINT>(GBufferType::VISIBILITY);
            D3D12_RESOURCE_BARRIER beforeCompute[g_kGEOMETRY_GBUFFER_COUNT + 2]{};
            UINT beforeCount = 0;
            beforeCompute[beforeCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_GBufferTargets[visibilityIndex].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
            {
                beforeCompute[beforeCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    m_GBufferTargets[i].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                    D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            }
            if (m_UseLowResDepth)
            {
                beforeCompute[beforeCount++] =
                    CD3DX12_RESOURCE_BARRIER::Transition(m_LowResDepthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
            }
            else
            {
                beforeCompute[beforeCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    m_DepthStencilBuffer.Get(), m_DepthStencilState, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                m_DepthStencilState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
            }
            m_CommandList->ResourceBarrier(beforeCount, beforeCompute);
            {
                RenderProfiler::ScopedEvent profile("Compute GBuffer", m_CommandList.Get());
                const UINT depthIndex = m_UseLowResDepth ? g_kLOW_RES_DEPTH_SRV_INDEX : g_kDEPTH_SRV_INDEX;
                const CD3DX12_GPU_DESCRIPTOR_HANDLE depthSrv(
                    m_CbvHeap->GetGPUDescriptorHandleForHeapStart(), depthIndex,
                    m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV));
                VisibilityBuffer::GenerateGBuffer(m_CommandList.Get(), m_GBufferSrvHandles[visibilityIndex], depthSrv,
                                                  m_SceneWidth, m_SceneHeight);
            }
            D3D12_RESOURCE_BARRIER afterCompute[g_kGEOMETRY_GBUFFER_COUNT + 2]{};
            afterCompute[0] = CD3DX12_RESOURCE_BARRIER::Transition(m_GBufferTargets[visibilityIndex].Get(),
                                                                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                                   D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
            {
                afterCompute[i + 1] = CD3DX12_RESOURCE_BARRIER::Transition(m_GBufferTargets[i].Get(),
                                                                           D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            auto* sceneDepth = m_UseLowResDepth ? m_LowResDepthBuffer.Get() : m_DepthStencilBuffer.Get();
            afterCompute[g_kGEOMETRY_GBUFFER_COUNT + 1] = CD3DX12_RESOURCE_BARRIER::Transition(
                sceneDepth, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_CommandList->ResourceBarrier(_countof(afterCompute), afterCompute);
            if (!m_UseLowResDepth)
            {
                m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            }
            TryFieldSpherePreview();
            m_IsDeferredGeometryPass = false;
            m_IsSceneColorForwardPass = false;
            return;
        }

        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            if (!m_GBufferTargets[i])
            {
                m_IsDeferredGeometryPass = false;
                return;
            }
        }

        UINT barrierCount = 0;
        D3D12_RESOURCE_BARRIER barriers[g_kGEOMETRY_GBUFFER_COUNT + 2]{};
        for (UINT i = 0; i < g_kGEOMETRY_GBUFFER_COUNT; ++i)
        {
            barriers[barrierCount++] =
                CD3DX12_RESOURCE_BARRIER::Transition(m_GBufferTargets[i].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }

        if (m_UseLowResDepth)
        {
            barriers[barrierCount++] =
                CD3DX12_RESOURCE_BARRIER::Transition(m_LowResDepthBuffer.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE,
                                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        }
        else
        {
            barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_DepthStencilBuffer.Get(), m_DepthStencilState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }

        m_CommandList->ResourceBarrier(barrierCount, barriers);
        TryFieldSpherePreview();
        m_IsDeferredGeometryPass = false;
        m_IsSceneColorForwardPass = false;
        return;
    }

    D3D12_RESOURCE_BARRIER barriers[2]{};
    barriers[0] = CD3DX12_RESOURCE_BARRIER::Transition(GetRenderTarget(RenderTargetType::Scene).Get(),
                                                       D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    barriers[1] = CD3DX12_RESOURCE_BARRIER::Transition(m_DepthStencilBuffer.Get(), m_DepthStencilState,
                                                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    m_CommandList->ResourceBarrier(2, barriers);
    m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    m_IsDeferredGeometryPass = false;
    m_IsSceneColorForwardPass = false;
}

void ScenePasses::RenderVelocityBuffer()
{
    g_VelocityDepthReadActive = false;
    PostProcessPass::UpdateCameraConstants();
    if (m_RenderMode != RenderMode::DEFERRED || !m_CommandList || !m_AaRootSignature)
    {
        return;
    }

    const UINT velocityIndex = static_cast<UINT>(GBufferType::VELOCITY);
    ID3D12PipelineState* velocityPso = PsoManager::GetVelocityPso();
    if (!velocityPso || !m_GBufferTargets[velocityIndex])
    {
        return;
    }

    D3D12_RESOURCE_BARRIER toVelocityRt = CD3DX12_RESOURCE_BARRIER::Transition(
        m_GBufferTargets[velocityIndex].Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
        D3D12_RESOURCE_STATE_RENDER_TARGET);
    m_CommandList->ResourceBarrier(1, &toVelocityRt);

    m_CommandList->OMSetRenderTargets(1, &m_GBufferRtvHandles[velocityIndex], FALSE, nullptr);
    m_CommandList->SetPipelineState(velocityPso);
    m_CommandList->SetGraphicsRootSignature(m_AaRootSignature.Get());
    RenderFrame::SetDescriptorHeap();
    m_CommandList->RSSetViewports(1, &m_Viewport);
    m_CommandList->RSSetScissorRects(1, &m_ScissorRect);

    if (m_PostProcessConstantBuffer)
    {
        m_CommandList->SetGraphicsRootConstantBufferView(0, m_PostProcessConstantBuffer->GetGPUVirtualAddress() +
                                                                GetPostProcessFrameOffset());
    }
    m_CommandList->SetGraphicsRootDescriptorTable(1, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::DEPTH)]);
    m_CommandList->SetGraphicsRootDescriptorTable(2, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::DEPTH)]);
    m_CommandList->SetGraphicsRootDescriptorTable(3, m_GBufferSrvHandles[static_cast<UINT>(GBufferType::DEPTH)]);

    const EntityID activeCam = Camera::GetCameraEntity();
    XMMATRIX currView = XMMatrixIdentity();
    XMMATRIX currProj = XMMatrixIdentity();
    bool isOrtho = false;
    if (activeCam != g_kINVALID_ENTITY && ComponentManager::HasComponent<CameraComponent>(activeCam))
    {
        Camera::GetCameraMatrices(activeCam, currView, currProj);
        isOrtho = ComponentManager::GetComponentUnchecked<CameraComponent>(activeCam).IsOrthographic;
    }

    const XMMATRIX prevView = XMLoadFloat4x4(&m_PrevViewMatrix);
    const XMMATRIX prevProj = XMLoadFloat4x4(&m_PrevProjMatrix);

    // Camera-relative clip-to-previous-clip reprojection cancels large Earth-scale origins
    // in double precision before FP32 matrix math, keeping motion vectors exact everywhere.
    XMMATRIX reproject = XMMatrixIdentity();
    if (isOrtho)
    {
        reproject = XMMatrixInverse(nullptr, currView * currProj) * (prevView * prevProj);
    }
    else
    {
        XMMATRIX currRot = currView;
        currRot.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
        XMMATRIX prevRot = prevView;
        prevRot.r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);

        double deltaX = 0.0;
        double deltaY = 0.0;
        double deltaZ = 0.0;
        const auto& planetCam = UnifiedField::PlanetCamera::Get();
        if (ProceduralScene::WantsGpuGlobe() && UnifiedField::PlanetGlobe::IsPlanetCameraModeEnabled() &&
            planetCam.Initialized)
        {
            deltaX = planetCam.LastRenderedEye.x - planetCam.PrevRenderedEye.x;
            deltaY = planetCam.LastRenderedEye.y - planetCam.PrevRenderedEye.y;
            deltaZ = planetCam.LastRenderedEye.z - planetCam.PrevRenderedEye.z;
        }
        else
        {
            const XMMATRIX invCurrView = XMMatrixInverse(nullptr, currView);
            const XMMATRIX invPrevView = XMMatrixInverse(nullptr, prevView);
            XMFLOAT3 currEye{};
            XMFLOAT3 prevEye{};
            XMStoreFloat3(&currEye, invCurrView.r[3]);
            XMStoreFloat3(&prevEye, invPrevView.r[3]);
            deltaX = double(currEye.x) - double(prevEye.x);
            deltaY = double(currEye.y) - double(prevEye.y);
            deltaZ = double(currEye.z) - double(prevEye.z);
        }

        const XMMATRIX invCurrRotProj = XMMatrixInverse(nullptr, currRot * currProj);
        const XMMATRIX shiftEye = XMMatrixTranslation(
            static_cast<float>(deltaX), static_cast<float>(deltaY), static_cast<float>(deltaZ));
        reproject = invCurrRotProj * shiftEye * (prevRot * prevProj);
    }

    const XMMATRIX transposedReproject = XMMatrixTranspose(reproject);
    float constants[20] = {};
    memcpy(constants, &transposedReproject, sizeof(XMFLOAT4X4));
    constants[16] = 1.0f / max(static_cast<float>(m_SceneWidth), 1.0f);
    constants[17] = 1.0f / max(static_cast<float>(m_SceneHeight), 1.0f);
    constants[18] = IsVelocityDepthIndependent(constants) ? 1.0f : 0.0f;
    m_CommandList->SetGraphicsRoot32BitConstants(4, 20, constants, 0);
    m_CommandList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_CommandList->DrawInstanced(3, 1, 0, 0);
    ID3D12Resource* depth = m_UseLowResDepth ? m_LowResDepthBuffer.Get() : m_DepthStencilBuffer.Get();
    if (depth)
    {
        const auto readDepth = CD3DX12_RESOURCE_BARRIER::Transition(depth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                                                    D3D12_RESOURCE_STATE_DEPTH_READ);
        m_CommandList->ResourceBarrier(1, &readDepth);
        const UINT index = m_UseLowResDepth ? g_kLOW_DEPTH_READ_DSV_INDEX : g_kFULL_DEPTH_READ_DSV_INDEX;
        const auto readOnlyDsv =
            CD3DX12_CPU_DESCRIPTOR_HANDLE(m_DsvHeap->GetCPUDescriptorHandleForHeapStart(), index,
                                          m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_DSV));
        m_CommandList->OMSetRenderTargets(1, &m_GBufferRtvHandles[velocityIndex], FALSE, &readOnlyDsv);
        g_VelocityDepthReadActive = true;
        if (!m_UseLowResDepth)
        {
            m_DepthStencilState = D3D12_RESOURCE_STATE_DEPTH_READ;
        }
    }
}

void ScenePasses::EndVelocityBuffer()
{
    if (m_RenderMode != RenderMode::DEFERRED || !m_CommandList)
    {
        return;
    }
    D3D12_RESOURCE_BARRIER barriers[2]{};
    UINT barrierCount = 0;
    if (g_VelocityDepthReadActive)
    {
        m_CommandList->OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        ID3D12Resource* depth = m_DepthStencilBuffer.Get();
        if (m_UseLowResDepth)
        {
            depth = m_LowResDepthBuffer.Get();
        }
        barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(depth, D3D12_RESOURCE_STATE_DEPTH_READ,
                                                                        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        if (!m_UseLowResDepth)
        {
            m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }
        g_VelocityDepthReadActive = false;
    }
    const UINT velocityIndex = static_cast<UINT>(GBufferType::VELOCITY);
    if (m_GBufferTargets[velocityIndex])
    {
        barriers[barrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            m_GBufferTargets[velocityIndex].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    if (barrierCount > 0)
    {
        m_CommandList->ResourceBarrier(barrierCount, barriers);
    }
}

