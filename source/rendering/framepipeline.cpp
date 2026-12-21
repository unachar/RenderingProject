#include "pch.h"
#include "../effects/niagarascene.h"
#include "transmittanceshadows.h"
#include "framepipeline.h"
#include "systemmanager.h"
#include "rendergraph.h"
#include "graphicsdevice.h"
#include "postprocesssystem.h"
#include "rendertargets.h"
#include "scenepasses.h"
#include "postprocesspass.h"
#include "lightingresources.h"
#include "vertexdeformation.h"
#include "meshshaderpipeline.h"
#include "raytracing.h"
#include "gpuscene/gpuscene.h"
#include "gpudriven/gpudrivenrenderer.h"
#include "gpudriven/gpudrivenvalidation.h"
#include "impostorrenderer.h"
#include "meshnodes/meshnoderenderer.h"
#include "world.h"
#include "componentmanager.h"
#include "editorvisibility.h"

namespace
{
    // PS_SRV at both pass boundaries. Only a real raster update opens the write
    // interval; a full-DXR or completely cached frame never invalidates the atlas.
    struct ShadowAtlasWriteScope
    {
        ID3D12GraphicsCommandList* Commands;
        ID3D12Resource* Atlas;
        bool Writing = false;

        void Begin()
        {
            if (!Writing && Atlas)
            {
                const auto b = CD3DX12_RESOURCE_BARRIER::Transition(Atlas,
                    D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_DEPTH_WRITE);
                Commands->ResourceBarrier(1, &b);
                Writing = true;
            }
        }
        ~ShadowAtlasWriteScope()
        {
            if (Writing)
            {
                const auto b = CD3DX12_RESOURCE_BARRIER::Transition(Atlas,
                    D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                Commands->ResourceBarrier(1, &b);
            }
        }
    };
}

void FramePipeline::Execute()
{
    ID3D12GraphicsCommandList* commandList = GraphicsDevice::GetCommandList();
    ScenePasses::PrepareStaticShadowCache();
    VertexDeformation::PrepareFrame(commandList, GraphicsDevice::GetFrameIndex());
    MeshShaderPipeline::BeginFrame();
    static RenderGraph graph;
    static bool graphReady = false;
    static ComPtr<ID3D12Resource> importedShadow;
    auto* shadowResource = RenderTargets::GetShadowDepthResource();
    if (importedShadow.Get() != shadowResource)
    {
        graph.Reset();
        graphReady = false;
        importedShadow = shadowResource;
    }

    if (!graphReady)
    {
        if (graph.GetPassCount() == 0)
        {
            RenderGraph::ImportedResource shadowDepthResource{};
            shadowDepthResource.Name = "Shadow Depth";
            shadowDepthResource.Resource = importedShadow.Get();
            shadowDepthResource.InitialState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            shadowDepthResource.FinalState = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
            shadowDepthResource.HasFinalState = true;
            const auto shadowDepth = graph.ImportResource(shadowDepthResource);

            const auto gpuScene = graph.CreateLogicalResource("GPU Scene");
            graph.AddPass(
                "GPU Scene",
                [gpuScene](RenderGraph::PassBuilder& builder) {
                    builder.Write(gpuScene);
                },
                [](ID3D12GraphicsCommandList* list) {
                    RenderProfiler::ScopedEvent profile("GPU Scene", list);
                    GpuScene::Execute(list);
                });
            const auto geometry = graph.CreateLogicalResource("Geometry Buffers");
            const auto sceneDepth = graph.CreateLogicalResource("Scene Depth");
            const auto velocity = graph.CreateLogicalResource("Velocity");
            const auto sceneColor = graph.CreateLogicalResource("Scene Color");
            const auto editorScene = graph.CreateLogicalResource("Editor Scene");

            graph.AddPass(
                "Shadow",
                [shadowDepth, gpuScene](RenderGraph::PassBuilder& builder) {
                    // The pass owns a balanced internal DSV interval. Its contract with
                    // subsequent consumers stays read-only even when no page is dirty.
                    builder.Read(gpuScene).Write(shadowDepth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("Shadow", passCommandList);
                    // フェーズ3の GBV は本番の GPU Scene と不透明描画パスを検証する。
                    // フルフレームの CPU フォールバックと補助パスは別途検証する。
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    if (!Raytracing::NeedsRasterShadowMaps())
                    {
                        return;
                    }
                    ShadowAtlasWriteScope atlasWrite{passCommandList, importedShadow.Get()};
                    const UINT shadowLightCount = LightingResources::GetShadowLightCount();
                    for (UINT shadowIndex = 0; shadowIndex < shadowLightCount; ++shadowIndex)
                    {
                        if (!LightingResources::ShouldRenderShadowPass(shadowIndex))
                        {
                            continue;
                        }
                        atlasWrite.Begin();
                        if (LightingResources::UseStaticShadowCache(shadowIndex))
                        {
                            UINT stationarySlice = 0;
                            if (LightingResources::ShouldRenderStaticShadowPass(shadowIndex) &&
                                ScenePasses::BeginShadowPass(shadowIndex, false, &stationarySlice))
                            {
                                RenderProfiler::ScopedEvent stationary("Stationary Shadow Update", passCommandList);
                                LightingResources::SetShadowCasterSubset(
                                    LightingResources::ShadowCasterSubset::Stationary);
                                SystemManager::DrawSystem(RenderPass::ShadowMap, false);
                                ScenePasses::EndStaticShadowPass(stationarySlice);
                            }
                            const bool restored = ScenePasses::RestoreStaticShadowDepth(shadowIndex);
                            if (ScenePasses::BeginShadowPass(shadowIndex, restored))
                            {
                                LightingResources::SetShadowCasterSubset(
                                    restored ? LightingResources::ShadowCasterSubset::Moving
                                             : LightingResources::ShadowCasterSubset::All);
                                SystemManager::DrawSystem(RenderPass::ShadowMap, false);
                                ScenePasses::EndShadowPass();
                            }
                            LightingResources::SetShadowCasterSubset(LightingResources::ShadowCasterSubset::All);
                            continue;
                        }
                        if (ScenePasses::BeginShadowPass(shadowIndex))
                        {
                            SystemManager::DrawSystem(RenderPass::ShadowMap, false);
                            ScenePasses::EndShadowPass();
                        }
                    }
                    ScenePasses::EndShadowPassBatch();
                    if (shadowLightCount > 0)
                    {
                        LightingResources::SetCurrentShadowPassIndex(0);
                        LightingResources::UpdateShadowConstantBuffer();
                    }
                });

            const auto transmission = graph.CreateLogicalResource("Transparent Shadow Transmission");
            graph.AddPass(
                "Transparent Shadows",
                [shadowDepth, gpuScene, transmission](RenderGraph::PassBuilder& builder) {
                    builder.Read(gpuScene)
                        .Read(shadowDepth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                        .Write(transmission);
                },
                [](ID3D12GraphicsCommandList* list) {
                    RenderProfiler::ScopedEvent profile("Transparent Shadows", list);
                    if (GPUDrivenValidation::IsGpuValidationRun() || !TransmittanceShadows::HasCasters())
                    {
                        return;
                    }
                    for (UINT shadow = 0; shadow < LightingResources::GetShadowLightCount(); ++shadow)
                    {
                        if (!LightingResources::ShouldRenderShadowPass(shadow))
                        {
                            continue;
                        }
                        for (UINT peel = 0; peel < RendererState::g_kTRANSMITTANCE_SHADOW_LAYERS; ++peel)
                        {
                            if (!TransmittanceShadows::BeginPass(shadow, peel))
                            {
                                continue;
                            }
                            SystemManager::DrawSystem(RenderPass::TransmittanceShadow, false);
                            TransmittanceShadows::EndPass();
                        }
                    }
                    ScenePasses::EndShadowPassBatch();
                    LightingResources::SetCurrentShadowPassIndex(0);
                    LightingResources::UpdateShadowConstantBuffer();
                });

            graph.AddPass(
                "GBuffer / Opaque",
                [shadowDepth, geometry, sceneDepth, gpuScene, transmission](RenderGraph::PassBuilder& builder) {
                    builder.Read(transmission)
                        .Read(gpuScene)
                        .Read(shadowDepth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                        .Write(geometry)
                        .Write(sceneDepth);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("GBuffer / Opaque", passCommandList);
                    const auto submissionStart = chrono::steady_clock::now();
                    if (!GPUDrivenValidation::IsGpuValidationRun())
                    {
                        // 保留中のインポスターを1件ベイク（レンダーターゲット設定前に行う）。
                        RenderProfiler::ScopedEvent p("GBuffer: Impostor Bake", passCommandList);
                        ImpostorRenderer::ProcessPendingBakes(passCommandList);
                    }
                    // 内訳を計測（GBuffer の CPU 時間がどこで使われているかを特定するため）
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: Begin", passCommandList);
                        ScenePasses::BeginScenePass();
                    }
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: GPU Driven Draw", passCommandList);
                        GPUDrivenRenderer::Draw(passCommandList);
                    }
                    if (!GPUDrivenValidation::IsGpuValidationRun())
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: Systems (CPU path)", passCommandList);
                        SystemManager::DrawSystem(RenderPass::PrimaryScene, false);
                    }
                    bool phaseTwo = false;
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: Occlusion Hierarchy", passCommandList);
                        phaseTwo = ScenePasses::BuildOcclusionHierarchyAndBeginPhaseTwo();
                    }
                    if (phaseTwo)
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: Systems Phase 2", passCommandList);
                        SystemManager::DrawSystem(RenderPass::OcclusionPhase2, false);
                    }
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: GPU Driven Phase 2", passCommandList);
                        GPUDrivenRenderer::DrawSecondPass(passCommandList);
                    }
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: Build HiZ", passCommandList);
                        GPUDrivenRenderer::BuildHiZ(passCommandList);
                    }
                    {
                        RenderProfiler::ScopedEvent p("GBuffer: End", passCommandList);
                        ScenePasses::EndScenePass();
                    }
                    GPUDrivenRenderer::RecordOpaqueSubmission(
                        chrono::duration<double, milli>(chrono::steady_clock::now() - submissionStart).count());
                });

            graph.AddPass(
                "Velocity",
                [sceneDepth, velocity](RenderGraph::PassBuilder& builder) {
                    builder.Read(sceneDepth).Write(velocity);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("Velocity", passCommandList);
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    ScenePasses::RenderVelocityBuffer();
                    SystemManager::DrawSystem(RenderPass::Velocity, false);
                    GPUDrivenRenderer::DrawVelocity(passCommandList);
                    ScenePasses::EndVelocityBuffer();
                });

            graph.AddPass(
                "Deferred / Forward+ / PostProcess",
                [shadowDepth, geometry, sceneDepth, velocity, sceneColor, editorScene, transmission,
                 gpuScene](RenderGraph::PassBuilder& builder) {
                    builder.Read(gpuScene)
                        .Read(shadowDepth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)
                        .Read(transmission)
                        .Read(geometry)
                        .Read(sceneDepth)
                        .Read(velocity)
                        .Write(sceneColor)
                        .Write(editorScene);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("Deferred / Forward+ / PostProcess", passCommandList);
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    PostProcessSystem postProcess;
                    postProcess.Draw(RenderPass::PrimaryScene, false);
                });

            graph.AddPass(
                "Editor Overlay / Niagara",
                [sceneColor, editorScene](RenderGraph::PassBuilder& builder) {
                    builder.Read(sceneColor).ReadWrite(editorScene);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("Editor Overlay / Niagara", passCommandList);
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    NiagaraScene::Update();
                    bool hasOverlaySprites = false;
                    for (EntityID entity : World::GetView<SpriteComponent>())
                    {
                        if (EditorVisibility::IsHidden(entity))
                        {
                            continue;
                        }
                        const auto& sprite = ComponentManager::GetComponentUnchecked<SpriteComponent>(entity);
                        if (!sprite.Is3D && sprite.VertexBufferView.BufferLocation != 0)
                        {
                            hasOverlaySprites = true;
                            break;
                        }
                    }
                    const bool hasNiagara = NiagaraScene::HasDrawableParticles();
                    if (!hasOverlaySprites && !hasNiagara)
                    {
                        return;
                    }
                    ScenePasses::BeginEditorSceneOverlayPass();
                    if (hasOverlaySprites)
                    {
                        SystemManager::DrawSystem(RenderPass::OverlayScene, false);
                    }
                    if (hasNiagara)
                    {
                        NiagaraScene::Draw();
                    }
                    ScenePasses::EndEditorSceneOverlayPass();
                });

            const auto meshNodes = graph.CreateLogicalResource("Mesh Nodes Preview");
            graph.AddPass(
                "Mesh Nodes Preview",
                [meshNodes](RenderGraph::PassBuilder& builder) {
                    builder.Write(meshNodes);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("Mesh Nodes Preview", passCommandList);
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    MeshNodeRenderer::Execute(passCommandList);
                });

            graph.AddPass(
                "AntiAliasing",
                [sceneDepth, velocity, editorScene](RenderGraph::PassBuilder& builder) {
                    builder.Read(sceneDepth).Read(velocity).ReadWrite(editorScene);
                },
                [](ID3D12GraphicsCommandList* passCommandList) {
                    RenderProfiler::ScopedEvent profile("AntiAliasing", passCommandList);
                    if (GPUDrivenValidation::IsGpuValidationRun())
                    {
                        return;
                    }
                    PostProcessPass::ApplyAntiAliasing();
                });
        }

        // The shadow import is pinned above; a replacement resets the graph before replay.
        graphReady = graph.CompileForRepeatedExecution();
        if (!graphReady)
        {
            Debug::Log("ERROR: Frame RenderGraph compile failed: %s\n", graph.GetLastError().c_str());
            return;
        }
    }

    if (!graph.Execute(commandList))
    {
        Debug::Log("ERROR: Frame RenderGraph execution failed: %s\n", graph.GetLastError().c_str());
    }
}
