#include "pch.h"
#include "niagararenderer.h"
#include "neuralmaterial.h"
#include "materialpreview.h"
#include "animationpreviewwindow.h"
#include "modelmanager.h"
#include "assetthumbnailmanager.h"
#include "renderframe.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "renderconfiguration.h"
#include "graphicsdevice.h"
#include "lightingresources.h"
#include "lightinstancebuilder.h"
#include "texturemanager.h"
#include "materialmanager.h"
#include "materialgraphshader.h"
#include "imguimanager.h"
#include "world.h"
#include "renderquality.h"
#include "weathershelter.h"
#include "cloud/cloudrenderer.h"
#include "camera.h"
#include "daynightcycle.h"
#include "heightfogconstants.h"
#include "atmospherelut.h"
#include "temporalhistorycontext.h"
#include "renderprofiler.h"
#include "gpumemorybudget.h"
#include "advancedeffects.h"
#include "rayreflections.h"
#include "rendertargets.h"
#include "noisecachebindings.h"
#include "transmittanceshadows.h"
#include "rendering/field/fieldvolumeeditorpreview.h"
#include "rendering/field/fieldmesheditorbake.h"

void RenderFrame::BeginDraw()
{
    TemporalHistory::Context::BeginFrame(m_Width, m_Height);
    if (m_FrameLatencyWaitableObject)
    {
        WaitForSingleObjectEx(m_FrameLatencyWaitableObject, 1000, TRUE);
    }
    GpuMemoryBudget::Update();
    ModelManager::CollectRetiredAnimModels();
    RenderTargets::UpdateMemoryPolicy();
    Raytracing::ReleaseInactiveResources();
    RayReflections::ReleaseInactiveResources();
    AdvancedEffects::ReleaseInactiveResources();

    m_CommandAllocator[m_FrameIndex]->Reset();
    m_CommandList->Reset(m_CommandAllocator[m_FrameIndex].Get(), nullptr);
    LightInstanceBuilder::BeginFrame(m_FrameIndex);
    RenderProfiler::BeginFrame(m_Device.Get(), m_CommandQueue.Get(), m_CommandList.Get(), m_FrameIndex);
    {
        RenderProfiler::ScopedEvent profile("Texture Streaming / Material Updates", m_CommandList.Get());
        // Graph program updates enqueue copies for the streaming pass to record.
        MaterialManager::UpdateGraphPrograms();
        TextureManager::UpdateStreaming(m_CommandList.Get());
    }
    {
        RenderProfiler::ScopedEvent profile("Backbuffer Clear", m_CommandList.Get());
        NoiseCacheBindings::BeginFrame(m_CommandList.Get());

        m_CommandList->RSSetViewports(1, &m_Viewport);
        m_CommandList->RSSetScissorRects(1, &m_ScissorRect);

        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        barrier.Transition.pResource = m_RenderTargets[m_FrameIndex].Get();
        barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
        m_CommandList->ResourceBarrier(1, &barrier);

        CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle(m_RtvHeap->GetCPUDescriptorHandleForHeapStart(), m_FrameIndex,
                                                m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
        CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());

        m_CommandList->ClearRenderTargetView(rtvHandle, m_kSceneClearColor, 0, nullptr);
        m_CommandList->OMSetRenderTargets(1, &rtvHandle, FALSE, &dsvHandle);
    }

    m_DynamicVertexOffset = 0;

    SetDescriptorHeap();
    static uint64_t editorFrame = 0;
    AssetThumbnailManager::BeginFrame(++editorFrame);
    NiagaraRenderer::BeginFrame();
    {
        RenderProfiler::ScopedEvent profile("Editor Update", nullptr);
        ImGuiManager::Update();
    }

    // UI でシーンを読み替えるとライトの EntityID も変わるため、更新後のシーンからキャッシュを作る。
    // Publish one snapshot before lighting, clouds, and all fog consumers sample it.
    const auto& quality = RenderQuality::Get();
    static WeatherShelter::State shelter;
    if (quality.WeatherEnabled && quality.ProceduralWeather.Enabled)
    {
        const auto camera = Camera::GetCameraEntity();
        XMFLOAT3 position{};
        XMFLOAT4X4 viewStorage{};
        XMMATRIX view = XMMatrixIdentity(), projection = XMMatrixIdentity();
        const bool hasCamera = camera != g_kINVALID_ENTITY && Registry::IsAlive(camera) &&
            ComponentManager::HasComponent<TransformComponent>(camera);
        if (hasCamera)
        {
            position = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
            Camera::GetCameraMatrices(camera, view, projection);
        }
        XMStoreFloat4x4(&viewStorage, view);
        const auto& air = Science::ScienceEngine::Atmosphere();
        const double meters = air.MetersPerWorldUnit;
        const float temperature = HeightFogShader::DiurnalTemperatureCelsius(
            air.SurfaceTemperatureCelsius, Atmosphere::GetParameters().HeightFogDiurnalRange,
            DayNightCycle::GetSettings().Hours);
        const auto sceneGen = TemporalHistory::Context::Capture(0, 0, 0, 0).SceneGeneration;
        RenderQuality::AdvanceWeatherFrame(World::GetRawDeltaTime(), double(position.x) * meters,
                                          double(position.z) * meters, temperature, sceneGen,
                                          viewStorage._11, viewStorage._31);
        const auto& weather = RenderQuality::GetWeatherSample();
        if (hasCamera && quality.RoofWeatherOcclusion && (weather.Rain > 0.001f || weather.Snow > 0.001f))
        {
            RenderQuality::SetWeatherShelter(WeatherShelter::Update(shelter, World::GetRawDeltaTime(),
                position.x, position.y, position.z, meters, weather.WindX, weather.WindZ, sceneGen));
        }
        else
        {
            shelter.Reset();
            RenderQuality::SetWeatherShelter(1.0f);
        }
        float cloudBase = 0;
        const bool realCloud = hasCamera && CloudRenderer::TryGetWeatherCloudBase(cloudBase);
        RenderQuality::AdvanceWeatherScene(World::GetRawDeltaTime(), double(position.x) * meters,
            double(position.y) * meters, double(position.z) * meters, double(air.GroundWorldHeight) * meters,
            double(cloudBase) * meters, static_cast<float>(meters), realCloud);
    }
    else
    {
        RenderQuality::AdvanceWeatherFrame(0, 0, 0, 0, 0, 1, 0);
        shelter.Reset();
    }
    TransmittanceShadows::PrepareFrame();
    LightingResources::BeginFrame();
    // このフレームの空 LUT は直ちに非同期コンピュートキューへ記録・送信し、前フレームの
    // グラフィックス処理と重ねる。グラフィックスキューは GPU 上で完了を待つ。
    {
        RenderProfiler::ScopedEvent profile("Atmosphere LUT", m_CommandList.Get());
        AtmosphereLut::Update(m_CommandList.Get(), m_CommandQueue.Get(), m_FrameIndex);
    }
}

void RenderFrame::EndDraw()
{
    {
        RenderProfiler::ScopedEvent profile("EndDraw: Previews / MaterialGraph", m_CommandList.Get());
        NiagaraRenderer::RenderPreview();
        AnimationPreviewWindow::Render();
        MaterialPreview::Render();
        // マテリアルグラフの GPU 評価（ノードプレビュー / ベイク）。UI の後、ImGui の描画の前に記録する
        MaterialGraphGpu::Execute(m_CommandList.Get());
        NeuralMaterial::Execute(m_CommandList.Get());
        SetDescriptorHeap();
        UnifiedField::FieldVolumeEditorPreview::RecordBeforeEditorDraw();
        UnifiedField::FieldMeshEditorBake::RecordBeforeEditorDraw();
        AssetThumbnailManager::ProcessGenerationBudget();
    }
    {
        RenderProfiler::ScopedEvent profile("Procedural Color Tile Update", m_CommandList.Get());
        NoiseCacheBindings::FinishFrame(m_CommandList.Get());
    }
    m_CommandList->RSSetViewports(1, &m_Viewport);
    m_CommandList->RSSetScissorRects(1, &m_ScissorRect);
    if (m_CommandList)
    {
        CD3DX12_CPU_DESCRIPTOR_HANDLE rtvHandle(
            m_RtvHeap->GetCPUDescriptorHandleForHeapStart(), m_FrameIndex,
            m_Device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV));
        CD3DX12_CPU_DESCRIPTOR_HANDLE dsvHandle(m_DsvHeap->GetCPUDescriptorHandleForHeapStart());
        m_CommandList->OMSetRenderTargets(1, &rtvHandle, FALSE, nullptr);
        RenderProfiler::ScopedEvent profile("Editor Draw", m_CommandList.Get());
        ImGuiManager::Draw(m_CommandList.Get());
    }

    {
        RenderProfiler::ScopedEvent profile("Backbuffer Present Barrier", m_CommandList.Get());
        D3D12_RESOURCE_BARRIER endBarriers[2]{};
        UINT endBarrierCount = 0;
        if (m_DepthStencilState != D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
        {
            endBarriers[endBarrierCount] = CD3DX12_RESOURCE_BARRIER::Transition(
                m_DepthStencilBuffer.Get(), m_DepthStencilState, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            ++endBarrierCount;
            m_DepthStencilState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
        }

        endBarriers[endBarrierCount] = CD3DX12_RESOURCE_BARRIER::Transition(
            m_RenderTargets[m_FrameIndex].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PRESENT);
        ++endBarrierCount;

        m_CommandList->ResourceBarrier(endBarrierCount, endBarriers);
    }

    RenderProfiler::EndFrame(m_CommandList.Get());
    const HRESULT closeHr = m_CommandList->Close();
    if (!GraphicsDevice::CheckDeviceHealth(closeHr, "Command list close"))
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    ID3D12CommandList* ppCommandLists[] = {m_CommandList.Get()};
    m_CommandQueue->ExecuteCommandLists(_countof(ppCommandLists), ppCommandLists);
    LightInstanceBuilder::OnFrameExecuted(m_FrameIndex);
    UnifiedField::FieldMeshEditorBake::OnFrameExecuted();

    const UINT syncInterval = static_cast<UINT>(World::IsVSyncEnabled());
    UINT presentFlags;
    if ((syncInterval == 0 && m_AllowTearing))
    {
        presentFlags = DXGI_PRESENT_ALLOW_TEARING;
    }
    else
    {
        presentFlags = 0u;
    }
    const HRESULT presentHr = m_SwapChain->Present(syncInterval, presentFlags);
    if (!GraphicsDevice::CheckDeviceHealth(presentHr, "Present"))
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    const HRESULT signalHr = m_QueueTimeline.SignalFrame(m_CommandQueue.Get(), m_FenceValues[m_FrameIndex]);
    if (!GraphicsDevice::CheckDeviceHealth(signalHr, "Frame fence signal"))
    {
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    TextureManager::OnFrameSubmitted(m_FenceValues[m_FrameIndex]);
    UnifiedField::FieldVolumeEditorPreview::OnFrameSubmitted(m_FenceValues[m_FrameIndex]);
    UnifiedField::FieldMeshEditorBake::OnFrameSubmitted(m_FenceValues[m_FrameIndex]);
    GPUDrivenRenderer::EndFrame();
    m_FrameIndex = m_SwapChain->GetCurrentBackBufferIndex();

    const HRESULT waitHr = m_QueueTimeline.WaitForFrame(m_Device.Get(), m_FenceValues[m_FrameIndex]);
    if (FAILED(waitHr))
    {
        GraphicsDevice::CheckDeviceHealth(waitHr, "Frame slot wait");
        PostMessage(m_Hwnd, WM_CLOSE, 0, 0);
        return;
    }

    World::WaitForFrameLimit();
}

void RenderFrame::SetDescriptorHeap()
{
    ID3D12DescriptorHeap* heaps[] = {m_CbvHeap.Get()};
    m_CommandList->SetDescriptorHeaps(_countof(heaps), heaps);
}

