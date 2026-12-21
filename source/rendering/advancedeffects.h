#pragma once
#include "dxccompiler.h"
// =============================================================================================
// 高度な画面効果（AdvancedEffects）
//   ・フロクセル（3Dグリッド）方式のボリュームフォグ（大気 + 局所フォグ + ライトシャフト）
//   ・ヒストグラム方式の自動露出（Eye Adaptation）
//   ・モーションブラー
//   ・被写界深度（DOF）
//   線形HDRシーン（ブルーム・トーンマップ前）に対して実行する。
//   ヘッダーのみで完結（.vcxproj への追加不要）。シェーダーは実行時に DXC でコンパイルする。
// =============================================================================================
#include "pch.h"
#include "rendergraph.h"
#include "envflags.h"
#include "gpumemorybudget.h"
#include "rendererstate.h"
#include "renderprofiler.h"
#include "raytracing.h"
#include "shader16bit.h"
#include "camera.h"
#include "world.h"
#include "atmosphere.h"
#include "daynightcycle.h"
#include "localheightfog.h"
#include "graphicslog.h"
#include "graphicsdevice.h"
#include "renderquality.h"
#include "componentmanager.h"
#include "light.h"
#include "sun.h"
#include "cloud/cloudrenderer.h"
#include "gasvolumetexture.h"
#include "megalights.h"
#include "lightingresources.h"
#include "texturemanager.h"
#include <algorithm>
#include <cmath>
#include "persistentpsocache.h"
#include "heightfogconstants.h"

class AdvancedEffects final
{
  public:
    struct Settings
    {
        // ボリュームフォグ（有効時は従来のピクセル単位レイマーチ大気パスを置き換える）
        bool FroxelFog = false;
        int FroxelSliceCount = 64; // 奥行き方向の分割数
        int FroxelTileSize = 8;    // 画面方向のタイルサイズ（ピクセル）
        float FogNear = 0.5f;
        float FogFar = 100.0f;         // 従来の大気レイマーチ距離と同じ
        float FogHistoryWeight = 0.9f; // 時間方向の蓄積
        float FogScattering = 1.0f;    // 散乱強度（大気設定の光芒強度に乗算）
        float FogAmbient = 1.0f;       // 多重散乱近似（空の環境光）
        bool FogAnisotropicShafts = false; // ライト固有の光芒にも大気の Mie g を使う（従来は等方）
        // 自動露出
        bool AutoExposure = false;
        float ExposureCompensation = 0.0f; // 露出値（EV）
        float ExposureMinEv = -6.0f;
        float ExposureMaxEv = 8.0f;
        float ExposureSpeed = 2.5f;
        float ExposureLowPercent = 0.50f;
        float ExposureHighPercent = 0.95f;
        bool LocalExposure = false;
        float LocalExposureStrength = 0.65f;
        // モーションブラー
        bool MotionBlur = false;
        bool HalfResolutionLens = false;
        float MotionBlurShutter = 0.5f; // シャッター角 180度 = 0.5
        float MotionBlurMaxPixels = 32.0f;
        int MotionBlurSamples = 8;
        // 被写界深度
        bool DepthOfField = false;
        float FocusDistance = 5.0f;
        float FocusRange = 2.0f;
        float NearBlurStrength = 1.0f;
        float MaxBlurPixels = 12.0f;
        bool ScaleDofWithResolution = false;
    };

    static Settings& GetSettings()
    {
        return s_Settings;
    }

    static bool IsAvailable()
    {
        return s_Available;
    }

    // 有効な間は、デュアルフィルターのブルームが従来のブルーム後処理を置き換える。
    static bool IsDualBloomActive()
    {
        return s_Available && s_BloomAvailable && RenderQuality::Get().DualBloom;
    }

    static ID3D12Resource* GetBloomPreviewResource()
    {
        return IsDualBloomActive() && s_BloomRequested ? BloomResultResource() : nullptr;
    }

    // 従来のパスと同様、カメラの後処理選択（PostProcessType::BLOOM）に従う。
    static void SetBloomRequested(bool requested)
    {
        s_BloomRequested = requested;
    }

    static bool IsFroxelFogActive()
    {
        return s_Available && s_Settings.FroxelFog;
    }

    // 高さフォグのうちフロクセルが積分する範囲（その先は大気パスが積分する）。
    static HeightFogShader::FroxelCoverage GetHeightFogCoverage()
    {
        HeightFogShader::FroxelCoverage coverage;
        coverage.Active = IsFroxelFogActive();
        if (!coverage.Active)
        {
            return coverage;
        }
        coverage.GeometryStartDistance = FroxelFarDistance();
        // 合成（Composite）が物理スカイの空のピクセルを飛ばすときは、空の高さフォグは大気パスが最初から積分する。
        // 条件は UploadConstants のフォグのビット 2 と 4 と同じ。
        const auto& air = Atmosphere::GetParameters();
        const bool skipsPhysicalSky = air.Enabled && air.PhysicalSky && !GasVolumeTexture::Resource() &&
                                      !CloudRenderer::IsActive();
        coverage.SkyStartDistance = skipsPhysicalSky ? 0.0f : coverage.GeometryStartDistance;
        return coverage;
    }

    // フロクセルのパスを動かすか（ユーザーのフォグ設定、または NaturalScience の気体場）。
    static bool FogPassNeeded()
    {
        return s_Settings.FroxelFog || GasVolumeTexture::Wanted();
    }

    static float GetLastExposure()
    {
        return s_LastExposureShown;
    }

    static bool IsHalfResolutionLensActive()
    {
        return s_HalfActive;
    }

    static bool Initialize(ID3D12Device* device, ID3D12DescriptorHeap* engineHeap)
    {
        Shutdown();
        if (!device || !engineHeap)
        {
            return false;
        }
        s_Device = device;
        s_EngineHeap = engineHeap;
        s_Increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        for (auto& revision : s_IesDescriptorRevisions)
        {
            revision = 0;
        }

        CD3DX12_DESCRIPTOR_RANGE ranges[7];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kSrvCount, 0);
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, kUavCount, 0);
        // 5〜8：MegaLights（M6）のグリッド定数 / ライト / セル / セル内ライト（フロクセルのローカルライト）
        ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 11);
        ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 2, 0, 11);
        ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, RendererState::g_kMAX_SRVS, 0, 5);
        ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 5, 31);
        // 15：大気 LUT の空の表示（散乱・透過率）。高さフォグの空の光（t0、t1 space12）
        ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 0, 12);
        CD3DX12_ROOT_PARAMETER parameters[17];
        parameters[0].InitAsConstantBufferView(0);
        parameters[1].InitAsDescriptorTable(1, &ranges[0]);
        parameters[2].InitAsDescriptorTable(1, &ranges[1]);
        parameters[3].InitAsShaderResourceView(10);
        parameters[4].InitAsShaderResourceView(11);
        parameters[5].InitAsConstantBufferView(1);
        parameters[6].InitAsShaderResourceView(12);
        parameters[7].InitAsShaderResourceView(13);
        parameters[8].InitAsShaderResourceView(14);
        parameters[9].InitAsDescriptorTable(1, &ranges[2]);
        parameters[10].InitAsDescriptorTable(1, &ranges[3]);
        parameters[11].InitAsConstants(4, 2);
        parameters[12].InitAsDescriptorTable(1, &ranges[4]);
        parameters[13].InitAsDescriptorTable(1, &ranges[5]);
        parameters[14].InitAsConstantBufferView(9);
        parameters[15].InitAsDescriptorTable(1, &ranges[6]);
        parameters[16].InitAsConstantBufferView(3); // シーンの LightParams（b1 は MegaLights）
        CD3DX12_STATIC_SAMPLER_DESC samplers[4] = {
            CD3DX12_STATIC_SAMPLER_DESC(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP),
            CD3DX12_STATIC_SAMPLER_DESC(1, D3D12_FILTER_MIN_MAG_MIP_POINT, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                        D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP),
            CD3DX12_STATIC_SAMPLER_DESC(2, D3D12_FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT,
                                        D3D12_TEXTURE_ADDRESS_MODE_BORDER, D3D12_TEXTURE_ADDRESS_MODE_BORDER,
                                        D3D12_TEXTURE_ADDRESS_MODE_BORDER, 0.0f, 1,
                                        D3D12_COMPARISON_FUNC_LESS_EQUAL, D3D12_STATIC_BORDER_COLOR_OPAQUE_WHITE),
            CD3DX12_STATIC_SAMPLER_DESC(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                        D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP)};
        const CD3DX12_ROOT_SIGNATURE_DESC root(_countof(parameters), parameters, _countof(samplers), samplers);
        ComPtr<ID3DBlob> blob, errors;
        if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
            FAILED(
                PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&s_Root))))
        {
            WriteGraphicsLog("AdvancedEffects: root signature failed\n");
            return false;
        }

        const struct
        {
            const char* Entry;
            ComPtr<ID3D12PipelineState>* Pipeline;
        } entries[] = {{"FogInject", &s_FogInject},
                       {"FogIntegrate", &s_FogIntegrate},
                       {"Composite", &s_Composite},
                       {"HistogramClear", &s_HistogramClear},
                       {"HistogramBuild", &s_HistogramBuild},
                       {"ExposureAdapt", &s_ExposureAdapt},
                       {"Resolve", &s_Resolve},
                       {"DepthOfField", &s_DepthOfField}};

        for (const auto& entry : entries)
        {
            blob.Reset();
            errors.Reset();
            if (FAILED(CompileEffectsShader(entry.Entry, &blob, &errors)))
            {
                WriteGraphicsLog("AdvancedEffects: %s compile failed: %s\n", entry.Entry,
                                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                Shutdown();
                return false;
            }
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = s_Root.Get();
            desc.CS = CD3DX12_SHADER_BYTECODE(blob.Get());
            if (FAILED(
                    PersistentPsoCache::Compute(device, desc, *entry.Pipeline)))
            {
                Shutdown();
                return false;
            }
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heap.NumDescriptors = kDescriptorsPerFrame * kFrames;
        if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s_Heap))) ||
            !CreateBuffer(s_Constants, kConstantStride * kFrames, D3D12_HEAP_TYPE_UPLOAD,
                          L"AdvancedEffects Constants") ||
            !CreateBuffer(s_Lights, kLightStride * kFrames, D3D12_HEAP_TYPE_UPLOAD, L"AdvancedEffects Fog Lights") ||
            !CreateBuffer(s_Histogram, 64 * sizeof(UINT), D3D12_HEAP_TYPE_DEFAULT, L"AdvancedEffects Histogram") ||
            !CreateBuffer(s_Exposure, kExposureFloats * sizeof(float), D3D12_HEAP_TYPE_DEFAULT,
                          L"AdvancedEffects Exposure"))
        {
            Shutdown();
            return false;
        }
        {
            const D3D12_RANGE noRead{0, 0};
            if (FAILED(s_Constants->Map(0, &noRead, reinterpret_cast<void**>(&s_MappedConstants))) ||
                !s_MappedConstants ||
                FAILED(s_Lights->Map(0, &noRead, reinterpret_cast<void**>(&s_MappedLights))) || !s_MappedLights)
            {
                Shutdown();
                return false;
            }
        }
        InitializeOptionalTiledDof();
        s_Available = true;
        s_BloomAvailable = InitializeBloom(device);
        WriteGraphicsLog("AdvancedEffects: initialized (froxel fog, auto exposure, motion blur, DOF, bloom=%d)\n",
                         s_BloomAvailable ? 1 : 0);
        return true;
    }

    static void Shutdown()
    {
        s_HalfLens[0].Reset();
        s_HalfLens[1].Reset();
        s_ResolveHalf.Reset();
        s_DofHalf.Reset();
        s_UpsampleLens.Reset();
        s_HalfWidth = s_HalfHeight = 0;
        s_HalfFormat = DXGI_FORMAT_UNKNOWN;
        s_HalfTried = s_HalfActive = false;
        s_Transient.Reset();
        s_AliasActive = false;
        s_Available = false;
        s_Root.Reset();
        s_Heap.Reset();
        s_FogInject.Reset();
        s_FogIntegrate.Reset();
        s_Composite.Reset();
        s_HistogramClear.Reset();
        s_HistogramBuild.Reset();
        s_ExposureAdapt.Reset();
        s_Resolve.Reset();
        s_DepthOfField.Reset();
        s_DofTiled.Reset();
        if (s_Constants && s_MappedConstants)
        {
            s_Constants->Unmap(0, nullptr);
            s_MappedConstants = nullptr;
        }
        if (s_Lights && s_MappedLights)
        {
            s_Lights->Unmap(0, nullptr);
            s_MappedLights = nullptr;
        }
        if (s_WeatherBloomConstants && s_MappedWeatherBloomConstants)
        {
            s_WeatherBloomConstants->Unmap(0, nullptr);
            s_MappedWeatherBloomConstants = nullptr;
        }
        s_Constants.Reset();
        s_Lights.Reset();
        s_Histogram.Reset();
        s_Exposure.Reset();
        s_Froxels[0].Reset();
        s_Froxels[1].Reset();
        s_Integrated.Reset();
        s_PostA.Reset();
        s_PostB.Reset();
        GasVolumeTexture::Shutdown();
        s_BloomAvailable = false;
        s_BloomRoot.Reset();
        s_BloomDownPso.Reset();
        s_BloomUpPso.Reset();
        s_BloomCombinePso.Reset();
        s_BloomVisibilityPso.Reset();
        s_BloomCombineCachedPso.Reset();
        s_FlareVisibility.Reset();
        s_BloomHeap.Reset();
        s_WeatherBloomConstants.Reset();
        s_BloomDown.Reset();
        s_BloomUp.Reset();
        s_BloomLevels = 0;
        s_Device.Reset();
        s_EngineHeap.Reset();
        s_Width = s_Height = 0;
        s_FroxelExtent = {};
        s_FogHistoryValid = false;
        s_ExposureReset = true;
    }

    static void ReleaseInactiveResources()
    {
        if (!GpuMemoryBudget::Options.Enabled || !GpuMemoryBudget::Options.ReleaseInactive)
        {
            return;
        }
        const auto& quality = RenderQuality::Get();
        const bool weather = quality.WeatherEnabled &&
            (RenderQuality::GetScreenRain() > 0.001f || RenderQuality::GetScreenSnow() > 0.001f ||
             RenderQuality::GetWeatherWorldFlags() != 0);
        const bool bloom = (quality.DualBloom && s_BloomRequested) || quality.LensFlare || quality.SunFlare || weather ||
                           quality.Diffusion;
        const bool lens = s_Settings.HalfResolutionLens && (s_Settings.MotionBlur || s_Settings.DepthOfField);
        const bool any = FogPassNeeded() || s_Settings.AutoExposure || s_Settings.MotionBlur ||
                         s_Settings.DepthOfField || bloom;
        const bool releaseFog = !FogPassNeeded() && s_Froxels[0];
        const bool releaseBloom = !bloom && s_BloomDown;
        const bool releaseLens = !lens && s_HalfLens[0];
        const bool releasePost = !any && s_PostA;
        if (!(releaseFog || releaseBloom || releaseLens || releasePost) || !GraphicsDevice::WaitForGpuIdle())
        {
            return;
        }
        if (releaseFog)
        {
            s_Froxels[0].Reset();
            s_Froxels[1].Reset();
            s_Integrated.Reset();
            s_FroxelExtent = {};
            s_FogHistoryValid = false;
        }
        if (releaseBloom)
        {
            s_BloomDown.Reset();
            s_BloomUp.Reset();
            s_BloomWidth = s_BloomHeight = s_BloomLevels = 0;
        }
        if (releaseLens)
        {
            s_HalfLens[0].Reset();
            s_HalfLens[1].Reset();
            s_HalfWidth = s_HalfHeight = 0;
            s_HalfActive = false;
        }
        if (releasePost)
        {
            s_PostA.Reset();
            s_PostB.Reset();
            if (s_AliasActive)
            {
                s_Histogram.Reset();
            }
            s_Transient.Reset();
            s_AliasActive = false;
            s_Width = s_Height = 0;
        }
    }

    // シーンは線形 HDR。開始時と終了時の状態は PIXEL_SHADER_RESOURCE。
    // 深度と速度は GBuffer のターゲット。開始時と終了時は PIXEL_SHADER_RESOURCE。
    static void Execute(ID3D12GraphicsCommandList* commands, ID3D12Resource* scene, ID3D12Resource* depth,
                        ID3D12Resource* velocity, UINT frameIndex, bool postProcessEnabled = true)
    {
        const Settings& settings = s_Settings;
        // The froxel pass also runs for the NaturalScience gas field alone; the atmosphere and local fog then
        // contribute nothing, so the per-pixel atmosphere pass keeps drawing the sky as before.
        const bool gasOnly = !settings.FroxelFog && GasVolumeTexture::Wanted();
        const bool fog = settings.FroxelFog || gasOnly;
        const bool exposure = postProcessEnabled && settings.AutoExposure;
        const bool motionBlur = postProcessEnabled && settings.MotionBlur && velocity;
        const bool dof = postProcessEnabled && settings.DepthOfField;
        if (!fog)
        {
            s_FogHistoryValid = false;
        }
        if (!exposure)
        {
            s_ExposureReset = true;
        }
        const auto& quality = RenderQuality::Get();
        const bool weather = quality.WeatherEnabled;
        const bool dualBloom = postProcessEnabled && quality.DualBloom && s_BloomRequested;
        const bool lensEffectsActive =
            postProcessEnabled &&
            (dualBloom || quality.LensFlare || quality.SunFlare ||
             (quality.Diffusion && quality.DiffusionAmount > 0.001f));
        const bool weatherOverlayActive = weather &&
            (RenderQuality::GetScreenRain() > 0.001f || RenderQuality::GetScreenSnow() > 0.001f ||
             RenderQuality::GetWeatherWorldFlags() != 0);
        const bool bloomPass = s_BloomAvailable && (lensEffectsActive || weatherOverlayActive);
        if (!s_Available || !commands || !scene || !depth || !(fog || exposure || motionBlur || dof || bloomPass))
        {
            return;
        }
        RenderProfiler::ScopedEvent profile("Advanced Effects (Fog / Exposure / MB / DOF / Bloom)", commands);
        const auto sceneDesc = scene->GetDesc();
        if (!EnsureTargets(static_cast<UINT>(sceneDesc.Width), sceneDesc.Height, sceneDesc.Format))
        {
            return;
        }

        const bool halfLens = s_Settings.HalfResolutionLens && (motionBlur || dof) && EnsureHalfLens();
        s_HalfActive = halfLens;
        const UINT slot = frameIndex % kFrames;
        ++s_Frame;
        const UINT current = s_Frame & 1u;
        // M6：グリッドがフォグ用に構築されていれば、グリッドのライトはフォグでも MegaLights が受け持つ
        s_MegaLightsFog = settings.FroxelFog && MegaLights::IsVolumetricGridActive();
        // With no fog, exposure or lens resolve, Composite and Resolve only copy scene color.
        // PostA is independent of the histogram/PostB alias. Leave that alias untouched here.
        const bool bloomOnly = bloomPass && !fog && !exposure && !motionBlur && !dof;
        const bool needsBloomMips = dualBloom || (postProcessEnabled && quality.LensFlare);
        const auto prepareBloom = [&] { return !needsBloomMips || EnsureBloomTargets(); };
        if (bloomOnly && prepareBloom())
        {
            BeginEffectRead(commands, scene, depth, nullptr);
            auto* result = ExecuteBloom(commands, slot, scene, depth, dualBloom, postProcessEnabled);
            CopyEffectResult(commands, scene, depth, nullptr, result);
            return;
        }
        if (fog)
        {
            GasVolumeTexture::Upload(s_Device.Get(), commands);
        }
        // 既存の TLAS を優先。DXR 用補助マップは不透明キャスターを含まないので流用しない。
        const D3D12_GPU_VIRTUAL_ADDRESS tlas = fog ? Raytracing::GetSceneAddress() : 0;
        const auto lightCB = fog ? LightingResources::GetCurrentLightConstantBufferAddress() : 0;
        ID3D12Resource* shadowMap = lightCB && !tlas && !Raytracing::UsesRaytracedShadows()
                                       ? LightingResources::GetShadowMapResource() : nullptr;
        bool useShadowMap = false;
        const UINT lightCount = fog ? UploadLights(slot, shadowMap ? &useShadowMap : nullptr) : 0u;
        if (!useShadowMap)
        {
            shadowMap = nullptr;
        }
        const float dofRadius = EffectiveDofRadius();
        UploadConstants(slot, lightCount, fog, gasOnly, exposure, motionBlur, dof, dofRadius);
        // With no medium, Composite only round-trips the scene through an identical
        // post format. Meter/resolve from the immutable scene SRV instead. Keep PostA
        // as a distinct *writable* destination for DOF and downstream ping-pong.
        const bool knownPostFormat = sceneDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT ||
                                     sceneDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM;
        const bool needComposite = fog || !knownPostFormat;
        WriteDescriptors(slot, scene, depth, velocity ? velocity : depth, current, shadowMap,
                         needComposite ? s_PostA.Get() : scene);

        ID3D12DescriptorHeap* heaps[] = {s_Heap.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetComputeRootSignature(s_Root.Get());
        commands->SetComputeRootConstantBufferView(0, s_Constants->GetGPUVirtualAddress() + slot * kConstantStride);
        commands->SetComputeRootDescriptorTable(1, Gpu(slot * kDescriptorsPerFrame));
        commands->SetComputeRootDescriptorTable(2, Gpu(slot * kDescriptorsPerFrame + kSrvCount));
        s_IesDescriptorRevisions[slot] = TextureManager::WriteIesProfileViews(
            Cpu(slot * kDescriptorsPerFrame + kIesOffset), s_IesDescriptorRevisions[slot]);
        commands->SetComputeRootDescriptorTable(12, Gpu(slot * kDescriptorsPerFrame + kIesOffset));
        const auto cloudConstants = CloudRenderer::CopyFogResources(
            s_Device.Get(), Cpu(slot * kDescriptorsPerFrame + kCloudOffset), frameIndex);
        ID3D12Resource* cloud = fog ? CloudRenderer::GetRenderedCloudResource(frameIndex) : nullptr;
        ID3D12Resource* cloudDepth = fog ? CloudRenderer::GetRenderedCloudDepth(frameIndex) : nullptr;
        D3D12_SHADER_RESOURCE_VIEW_DESC cloudView{};
        cloudView.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        cloudView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        cloudView.Format = DXGI_FORMAT_R16_FLOAT;
        cloudView.Texture3D.MipLevels = 1;
        const UINT cloudBase = slot * kDescriptorsPerFrame + kCloudOffset;
        s_Device->CreateShaderResourceView(CloudRenderer::GetSunOpticalDepth(), &cloudView, Cpu(cloudBase + 2));
        cloudView.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        cloudView.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
        cloudView.Texture2D.MipLevels = 1;
        s_Device->CreateShaderResourceView(cloud, &cloudView, Cpu(cloudBase + 3));
        cloudView.Format = DXGI_FORMAT_R32G32_FLOAT;
        s_Device->CreateShaderResourceView(cloudDepth, &cloudView, Cpu(cloudBase + 4));
        commands->SetComputeRootDescriptorTable(13, Gpu(slot * kDescriptorsPerFrame + kCloudOffset));
        AtmosphereLut::WriteSrvs(s_Device.Get(), Cpu(slot * kDescriptorsPerFrame + kSkyLutOffset),
                                 Cpu(slot * kDescriptorsPerFrame + kSkyLutOffset + 1));
        commands->SetComputeRootDescriptorTable(15, Gpu(slot * kDescriptorsPerFrame + kSkyLutOffset));
        commands->SetComputeRootConstantBufferView(
            14, cloudConstants ? cloudConstants
                               : s_Constants->GetGPUVirtualAddress() + slot * kConstantStride + kDisabledCloudOffset);
        const D3D12_GPU_VIRTUAL_ADDRESS lights = s_Lights->GetGPUVirtualAddress() + slot * kLightStride;
        // FogMieColor.w（影を利用可能）が立っている場合だけ TLAS スロットを読む。
        commands->SetComputeRootShaderResourceView(3, tlas ? tlas : lights);
        commands->SetComputeRootShaderResourceView(4, lights);
        MegaLights::BindFogCompute(commands, 5, 6, 7, 8, s_Constants->GetGPUVirtualAddress() + slot * kConstantStride,
                                   lights);

        BeginEffectRead(commands, scene, depth, velocity);

        const UINT groupsX = (s_Width + 7) / 8, groupsY = (s_Height + 7) / 8;
        if (fog)
        {
            ID3D12Resource* froxel = s_Froxels[current].Get();
            commands->SetComputeRootConstantBufferView(
                16, lightCB ? lightCB : s_Constants->GetGPUVirtualAddress() + slot * kConstantStride);
            {
                D3D12_RESOURCE_BARRIER fogBegin[2]{};
                UINT fogBeginCount = 0;
                if (shadowMap)
                {
                    fogBegin[fogBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                        shadowMap, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
                }
                fogBegin[fogBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    froxel, kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                commands->ResourceBarrier(fogBeginCount, fogBegin);
            }
            commands->SetPipelineState(s_FogInject.Get());
            commands->Dispatch((s_FroxelExtent.x + 7) / 8, (s_FroxelExtent.y + 7) / 8, s_FroxelExtent.z);
            {
                D3D12_RESOURCE_BARRIER fogMid[3]{};
                UINT fogMidCount = 0;
                fogMid[fogMidCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    froxel, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
                if (shadowMap)
                {
                    fogMid[fogMidCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                        shadowMap, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                }
                fogMid[fogMidCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_Integrated.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                commands->ResourceBarrier(fogMidCount, fogMid);
            }
            commands->SetPipelineState(s_FogIntegrate.Get());
            commands->Dispatch((s_FroxelExtent.x + 7) / 8, (s_FroxelExtent.y + 7) / 8, 1);
            s_FogHistoryValid = true;
        }
        if (needComposite)
        {
            D3D12_RESOURCE_BARRIER compositeBegin[4]{};
            UINT compositeBeginCount = 0;
            if (fog)
            {
                compositeBegin[compositeBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_Integrated.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
            }
            compositeBegin[compositeBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                s_PostA.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (cloud && cloudDepth)
            {
                compositeBegin[compositeBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloud, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
                compositeBegin[compositeBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloudDepth, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
            }
            commands->ResourceBarrier(compositeBeginCount, compositeBegin);
            commands->SetPipelineState(s_Composite.Get());
            commands->Dispatch(groupsX, groupsY, 1);
            D3D12_RESOURCE_BARRIER compositeEnd[3]{};
            UINT compositeEndCount = 0;
            if (cloud && cloudDepth)
            {
                compositeEnd[compositeEndCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloud, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
                compositeEnd[compositeEndCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloudDepth, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            compositeEnd[compositeEndCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                s_PostA.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
            commands->ResourceBarrier(compositeEndCount, compositeEnd);
        }
        if (exposure)
        {
            if (s_AliasActive)
            {
                s_Transient.Activate(0, commands);
            }
            commands->SetPipelineState(s_HistogramClear.Get());
            commands->Dispatch(1, 1, 1);
            UavBarrier(commands, s_Histogram.Get());
            commands->SetPipelineState(s_HistogramBuild.Get());
            commands->Dispatch(HistogramGroups(s_Width), HistogramGroups(s_Height), 1);
            UavBarrier(commands, s_Histogram.Get());
            commands->SetPipelineState(s_ExposureAdapt.Get());
            commands->Dispatch(1, 1, 1);
            UavBarrier(commands, s_Exposure.Get());
            s_ExposureReset = false;
        }
        if (s_AliasActive)
        {
            s_Transient.Activate(1, commands);
        }
        ID3D12Resource* result = s_PostB.Get();
        // Composite has already produced the fogged image. With no lens/exposure
        // work Resolve is an identity, and local exposure cannot be active alone.
        // Bloom picks the other post target from its actual input.
        const bool fogOnlyResolve = fog && knownPostFormat && !exposure && !motionBlur && !dof;
        if (fogOnlyResolve)
        {
            result = s_PostA.Get();
        }
        else if (halfLens)
        {
            RenderProfiler::ScopedEvent profile("Half resolution MB / DOF", commands);
            const UINT parameters[] = {s_HalfWidth, s_HalfHeight, dof ? 1u : 0u, 0};
            commands->SetComputeRoot32BitConstants(11, 4, parameters, 0);
            commands->SetComputeRootDescriptorTable(9, Gpu(slot * kDescriptorsPerFrame + kHalfSrvOffset));
            commands->SetComputeRootDescriptorTable(10, Gpu(slot * kDescriptorsPerFrame + kHalfUavOffset));
            Barrier(commands, s_HalfLens[0].Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commands->SetPipelineState(s_ResolveHalf.Get());
            commands->Dispatch((s_HalfWidth + 7) / 8, (s_HalfHeight + 7) / 8, 1);
            if (dof)
            {
                const D3D12_RESOURCE_BARRIER dofBegin[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(s_HalfLens[0].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                         kRead),
                    CD3DX12_RESOURCE_BARRIER::Transition(s_HalfLens[1].Get(), kRead,
                                                         D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
                commands->ResourceBarrier(_countof(dofBegin), dofBegin);
                commands->SetPipelineState(s_DofHalf.Get());
                commands->Dispatch((s_HalfWidth + 7) / 8, (s_HalfHeight + 7) / 8, 1);
                const D3D12_RESOURCE_BARRIER upsampleBegin[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(s_HalfLens[1].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                         kRead),
                    CD3DX12_RESOURCE_BARRIER::Transition(s_PostB.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
                commands->ResourceBarrier(_countof(upsampleBegin), upsampleBegin);
            }
            else
            {
                const D3D12_RESOURCE_BARRIER upsampleBegin[2] = {
                    CD3DX12_RESOURCE_BARRIER::Transition(s_HalfLens[0].Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                                                         kRead),
                    CD3DX12_RESOURCE_BARRIER::Transition(s_PostB.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)};
                commands->ResourceBarrier(_countof(upsampleBegin), upsampleBegin);
            }
            commands->SetPipelineState(s_UpsampleLens.Get());
            commands->Dispatch(groupsX, groupsY, 1);
            Barrier(commands, s_PostB.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
        }
        else
        {
            Barrier(commands, s_PostB.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commands->SetPipelineState(s_Resolve.Get());
            commands->Dispatch(groupsX, groupsY, 1);
            Barrier(commands, s_PostB.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
            result = s_PostB.Get();
            if (dof)
            {
                Barrier(commands, s_PostA.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                const bool tiled = UseTiledDof(dofRadius);
                commands->SetPipelineState(tiled ? s_DofTiled.Get() : s_DepthOfField.Get());
                commands->Dispatch(tiled ? (s_Width + 15u) / 16u : groupsX,
                                   tiled ? (s_Height + 15u) / 16u : groupsY, 1);
                Barrier(commands, s_PostA.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
                result = s_PostA.Get();
            }
        }

        // A failed direct allocation falls back to PostB without retrying or copying scene to itself.
        if (bloomPass && !bloomOnly && prepareBloom())
        {
            result = ExecuteBloom(commands, slot, result, depth, dualBloom, postProcessEnabled);
        }

        CopyEffectResult(commands, scene, depth, velocity, result);
    }

  private:
    static constexpr D3D12_RESOURCE_STATES kRead =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

    static void BeginEffectRead(ID3D12GraphicsCommandList* commands, ID3D12Resource* scene,
                                ID3D12Resource* depth, ID3D12Resource* velocity)
    {
        D3D12_RESOURCE_BARRIER begin[3];
        UINT count = 0;
        for (ID3D12Resource* input : {scene, depth, velocity})
        {
            if (input)
            {
                begin[count++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    input, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
            }
        }
        commands->ResourceBarrier(count, begin);
    }

    static void CopyEffectResult(ID3D12GraphicsCommandList* commands, ID3D12Resource* scene,
                                 ID3D12Resource* depth, ID3D12Resource* velocity, ID3D12Resource* result)
    {
        // シーンターゲットには UAV フラグがないため、結果をコピーして戻す。
        const D3D12_RESOURCE_BARRIER copy[] = {
            CD3DX12_RESOURCE_BARRIER::Transition(result, kRead, D3D12_RESOURCE_STATE_COPY_SOURCE),
            CD3DX12_RESOURCE_BARRIER::Transition(scene, kRead, D3D12_RESOURCE_STATE_COPY_DEST)};
        commands->ResourceBarrier(2, copy);
        commands->CopyResource(scene, result);
        D3D12_RESOURCE_BARRIER end[4] = {
            CD3DX12_RESOURCE_BARRIER::Transition(result, D3D12_RESOURCE_STATE_COPY_SOURCE, kRead),
            CD3DX12_RESOURCE_BARRIER::Transition(scene, D3D12_RESOURCE_STATE_COPY_DEST,
                                                 D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
        UINT count = 2;
        for (ID3D12Resource* input : {depth, velocity})
        {
            if (input)
            {
                end[count++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    input, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
        }
        commands->ResourceBarrier(count, end);

        ID3D12DescriptorHeap* engine[] = {s_EngineHeap.Get()};
        commands->SetDescriptorHeaps(1, engine);
    }

    static constexpr UINT kFrames = RendererState::g_kFRAME_COUNT;
    // Keep the existing committed UAV within one 64 KiB resource alignment.
    // The four global floats and a 32 px log-luma grid fit through 5120x2880.
    static constexpr UINT kExposureFloats = 65536 / sizeof(float);
    static constexpr UINT kSrvCount = 10; // t0..t9（t8 気体、t9 平行光源の影）
    static constexpr UINT kUavCount = 6;  // 書き込み先レジスター：u0～u5
    static constexpr UINT kHalfSrvOffset = kSrvCount + kUavCount, kHalfUavOffset = kHalfSrvOffset + 2;
    static constexpr UINT kIesOffset = kHalfUavOffset + 2;
    inline static uint64_t s_IesDescriptorRevisions[kFrames]{};
    static constexpr UINT kCloudOffset = kIesOffset + RendererState::g_kMAX_SRVS;
    static constexpr UINT kSkyLutOffset = kCloudOffset + 5;
    static constexpr UINT kDescriptorsPerFrame = kSkyLutOffset + 2;
    static constexpr UINT kMaxLights = 32;
    static constexpr UINT kMaxLocalFog = 16;

    struct alignas(16) FogLight
    {
        XMFLOAT4 PositionType, DirectionRange, Color, Extras, IesProfile;
    };

    struct alignas(16) Constants
    {
        XMFLOAT4X4 InvViewProjection, PrevViewProjection;
        XMFLOAT4 CameraPosition, PrevCameraPosition;
        XMUINT4 Extent, FroxelExtent;
        XMFLOAT4 FogDepth, FogMedium0, FogMedium1, FogRayleighColor, FogMieColor, FogAmbientColor;
        XMFLOAT4 ExposureParams, ExposureLimits, MotionBlurParams, DofParams;
        XMUINT4 Features;
        XMFLOAT4 LocalFogData0[kMaxLocalFog], LocalFogData1[kMaxLocalFog], LocalFogColor[kMaxLocalFog];
        XMUINT4 MegaLightsFog; // x: MegaLights のグリッドを使う, y: フロクセルあたりのサンプル数
        XMFLOAT4 GasVolumeMin; // NaturalScience の気体場：xyz = 範囲の最小（ワールド）、w = 有効フラグ
        XMFLOAT4 GasVolumeMax; // xyz = 範囲の最大（ワールド）、w = 凝縮物の非対称因子 g
        XMFLOAT4 HeightFogParams[HeightFogShader::kVectorCount]; // 大気パスと同じ高さフォグ
        XMFLOAT4 HeightFogSky; // xyz = 大気 LUT の太陽方向、w = 空の明るさ
        XMFLOAT4 LocalExposureParams;
        XMFLOAT4 FroxelHistoryGrid; // 最初の2セルの中心・その間隔の逆数・log2距離あたりのセル数
    };
    static_assert(offsetof(Constants, FroxelHistoryGrid) == 1296 && sizeof(Constants) == 1312);

    static constexpr UINT HistogramGroups(UINT extent)
    {
        // Each metering group covers a 32x32 tile, including the last even pixel on odd extents.
        return extent / 32u + static_cast<UINT>(extent % 32u != 0u);
    }

    static float FroxelNearDistance()
    {
        return (std::max)(0.05f, s_Settings.FogNear);
    }

    static float FroxelFarDistance()
    {
        return (std::max)(FroxelNearDistance() + 1.0f, s_Settings.FogFar);
    }

    static constexpr UINT kDisabledCloudOffset = (sizeof(Constants) + 255u) & ~255u;
    static constexpr UINT kConstantStride = kDisabledCloudOffset + CloudRenderer::kParameterStride;
    static constexpr UINT kLightStride = (sizeof(FogLight) * kMaxLights + 255u) & ~255u;

    static inline Settings s_Settings{};
    static inline bool s_Available = false;
    static inline ComPtr<ID3D12Device> s_Device;
    static inline ComPtr<ID3D12DescriptorHeap> s_EngineHeap, s_Heap;
    static inline ComPtr<ID3D12RootSignature> s_Root;
    static inline ComPtr<ID3D12PipelineState> s_FogInject, s_FogIntegrate, s_Composite, s_HistogramClear,
        s_HistogramBuild, s_ExposureAdapt, s_Resolve, s_DepthOfField;
    static inline ComPtr<ID3D12Resource> s_Constants, s_Lights, s_Histogram, s_Exposure;
    static inline BYTE* s_MappedConstants = nullptr;
    static inline BYTE* s_MappedLights = nullptr;
    static inline ComPtr<ID3D12Resource> s_Froxels[2], s_Integrated, s_PostA, s_PostB;
    static inline UINT s_Increment = 0, s_Width = 0, s_Height = 0, s_Frame = 0;
    static inline DXGI_FORMAT s_Format = DXGI_FORMAT_UNKNOWN;
    static inline XMUINT3 s_FroxelExtent{};
    static inline bool s_MegaLightsFog = false;
    static inline bool s_FogHistoryValid = false, s_ExposureReset = true;
    static inline float s_PrevShaftG = 0.0f;
    static inline bool s_PrevProceduralFog = false;
    static inline float s_PrevWeatherFogExtinction = 0.0f;
    static inline uint64_t s_PrevWeatherFogScene = 0;
    static inline float s_PrevFogNear = 0.0f, s_PrevFogFar = 0.0f;
    static inline XMFLOAT4X4 s_PrevViewProjection{};
    static inline XMFLOAT3 s_PrevCamera{};
    static inline float s_LastExposureShown = 1.0f;
    // --- デュアルフィルターのブルーム / レンズフレア / 天候の重ね合わせ ---
    static constexpr UINT kMaxBloomLevels = 8;
    static constexpr UINT kBloomTablesPerFrame = kMaxBloomLevels * 2 + 2;
    static constexpr UINT kBloomSrvCount = 6;                  // t4 = cloud transmittance, t5 = per-view flare visibility
    static constexpr UINT kBloomTableSize = kBloomSrvCount + 1; // 書き込み先レジスター：u0
    static inline bool s_BloomAvailable = false;
    static inline bool s_BloomRequested = false;
    static inline ComPtr<ID3D12RootSignature> s_BloomRoot;
    static inline ComPtr<ID3D12PipelineState> s_BloomDownPso, s_BloomUpPso, s_BloomCombinePso;
    static inline ComPtr<ID3D12PipelineState> s_BloomVisibilityPso, s_BloomCombineCachedPso;
    static inline ComPtr<ID3D12Resource> s_FlareVisibility;
    static inline ComPtr<ID3D12DescriptorHeap> s_BloomHeap;
    static inline ComPtr<ID3D12Resource> s_BloomDown, s_BloomUp;
    static inline ComPtr<ID3D12Resource> s_WeatherBloomConstants;
    static inline BYTE* s_MappedWeatherBloomConstants = nullptr;

    // b3: per-fence-slot upload; root signature remains under the 64 DWORD limit.
    struct alignas(16) WeatherBloomConstants
    {
        XMFLOAT4X4 InvRelativeViewProjection;
        XMFLOAT4 RaySettings; // metres/unit, ortho, ground Y, cloud base Y (relative metres)
        XMFLOAT4 BandA, BandB;
        uint32_t Seed, Cell;
        float FallDriftMeters, PixelCone;
        XMFLOAT4 RainRadiance;
        XMFLOAT4 ObserverDeltaM;
        Science::WeatherLightning::StrikeGpu Lightning;
    };
    static_assert(sizeof(WeatherBloomConstants) == 784 && offsetof(WeatherBloomConstants, Lightning) == 160);
    static constexpr UINT kWeatherBloomStride = (sizeof(WeatherBloomConstants) + 255u) & ~255u;
    static inline UINT s_BloomLevels = 0, s_BloomWidth = 0, s_BloomHeight = 0;

    struct BloomConstants
    {
        UINT DestinationWidth, DestinationHeight, SourceWidth, SourceHeight;
        float Threshold, Radius, Intensity, Normalization;
        float FlareIntensity, FlareHalo, RainIntensity, SnowIntensity;
        float Time, WindX;
        UINT FirstLevel, Flags;
        float DiffusionAmount, DiffusionRadius, DiffusionPad0, DiffusionPad1; // ディフュージョン（合成パス）
    };

    static_assert(sizeof(BloomConstants) == 80);

    // 太陽・月のレンズフレア（b1 = 太陽、b2 = 月。BloomCS.hlsl の FlareSource と同じ並び）。
    // 画面位置・色・円盤の大きさは CPU で求め、遮蔽（深度 + 雲の透過率）は GPU が円盤上の 64 点で判定する
    struct FlareSourceConstants
    {
        float U, V, Visible, Aspect;                    // 画面 UV、画面内 / 高度によるフェード、幅 / 高さ
        float ColorR, ColorG, ColorB, Intensity;        // 光源の色 × 強度（線形 HDR、露出前のシーンと同じ単位）
        float Glare, Starburst, Ghosts, Halo;           // 各成分の強さ
        float Anamorphic, Blades, Rotation, DiscRadius; // ストリーク、絞り羽根の枚数と向き、円盤の半径（画面の高さ基準の UV）
    };

    static_assert(sizeof(FlareSourceConstants) == 64);

    static constexpr UINT kBloomBoundedMipInput = 1u << 10u;

    static constexpr float kSunAngularRadius = 0.00465f;  // 太陽の視半径（約 0.27 度）
    static constexpr float kMoonAngularRadius = 0.00465f; // SkyAtmosphere.hlsli の月の円盤と同じ
    // CelestialLighting.hlsli の VirtualMoonDirection と同じ（ワールド +Z、仰角 35 度）
    static constexpr XMFLOAT3 kMoonDirection = {0.0f, 0.5735764f, 0.8191520f};

    static float SmoothStep(float edge0, float edge1, float x)
    {
        const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    }

    // CelestialLighting.hlsli の CelestialAtmosphereTransmission と同じ計算（球状の大気、8 区間）
    static XMFLOAT3 CelestialAtmosphereTransmission(float altitude, const XMFLOAT3& direction)
    {
        const AtmosphereParameters& atmosphere = Atmosphere::GetParameters();
        constexpr double kGround = 6360000.0, kTop = 6460000.0;
        const double originY = kGround + (std::max)(static_cast<double>(altitude), 2.0);
        const double projection = originY * direction.y;
        const double originSq = originY * originY;
        const double groundDiscriminant = projection * projection - originSq + kGround * kGround;
        if (groundDiscriminant >= 0.0 && -projection - sqrt(groundDiscriminant) > 0.0)
        {
            return {0.0f, 0.0f, 0.0f};
        }
        const double distance = -projection + sqrt((std::max)(projection * projection - originSq + kTop * kTop, 0.0));
        double rayleighDepth = 0.0, mieDepth = 0.0;
        for (int i = 0; i < 8; ++i)
        {
            const double a = i / 8.0, b = (i + 1) / 8.0;
            const double t = 0.5 * (a * a + b * b) * distance;
            const double x = direction.x * t, y = originY + direction.y * t, z = direction.z * t;
            const double height = (std::max)(sqrt(x * x + y * y + z * z) - kGround, 0.0);
            const double segment = (b * b - a * a) * distance;
            rayleighDepth += exp(-height / 8000.0) * segment;
            mieDepth += exp(-height / 1200.0) * segment;
        }
        const double scale = (std::max)(atmosphere.Density, 0.0f) / 0.36;
        const double rayleigh = (std::max)(atmosphere.RayleighStrength, 0.0f) / 0.42 * scale;
        const double mie = 21e-6 * (std::max)(atmosphere.MieStrength, 0.0f) / 0.075 * scale * mieDepth;
        return {static_cast<float>(exp(-5.8e-6 * rayleigh * rayleighDepth - mie)),
                static_cast<float>(exp(-13.5e-6 * rayleigh * rayleighDepth - mie)),
                static_cast<float>(exp(-33.1e-6 * rayleigh * rayleighDepth - mie))};
    }

    static FlareSourceConstants EmptyFlareSource()
    {
        FlareSourceConstants flare{};
        flare.Aspect = static_cast<float>(s_Width) / static_cast<float>((std::max)(s_Height, 1u));
        return flare;
    }

    // 無限遠の光源（towardSource は正規化済み）を画面へ投影し、フレアの定数を作る。
    // 画面から大きく外れる、カメラの後ろ、などで出さないときは Visible = 0 を返す
    static FlareSourceConstants ProjectFlareSource(const RenderQuality::Settings& quality, FXMVECTOR towardSource,
                                                   float angularRadius, const XMFLOAT3& color, float fade)
    {
        FlareSourceConstants flare = EmptyFlareSource();
        if (fade <= 0.0f || (color.x <= 0.0f && color.y <= 0.0f && color.z <= 0.0f))
        {
            return flare;
        }
        const EntityID camera = Camera::GetCameraEntity();
        if (camera == g_kINVALID_ENTITY || !ComponentManager::HasComponent<TransformComponent>(camera))
        {
            return flare;
        }
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(camera, view, projection);
        // 方向ベクトルとして投影（w = 0）：カメラ位置に依存しない無限遠の点
        const XMVECTOR clip = XMVector4Transform(XMVectorSetW(towardSource, 0.0f), view * projection);
        const float w = XMVectorGetW(clip);
        if (w <= 1e-5f)
        {
            return flare; // カメラの後ろ
        }
        const float ndcX = XMVectorGetX(clip) / w;
        const float ndcY = XMVectorGetY(clip) / w;
        // 画面外に少し出ていても、にじみは残す（画面端の外 30% でフェードアウト）
        const float edge = (std::max)(fabsf(ndcX), fabsf(ndcY));
        const float screenFade = std::clamp((1.3f - edge) / 0.3f, 0.0f, 1.0f);
        if (screenFade <= 0.0f)
        {
            return flare;
        }
        flare.U = ndcX * 0.5f + 0.5f;
        flare.V = -ndcY * 0.5f + 0.5f;
        flare.Visible = screenFade * fade;
        flare.ColorR = (std::max)(color.x, 0.0f);
        flare.ColorG = (std::max)(color.y, 0.0f);
        flare.ColorB = (std::max)(color.z, 0.0f);
        flare.Intensity = quality.SunFlareIntensity;
        flare.Glare = (std::max)(0.0f, quality.SunFlareGlare);
        flare.Starburst = (std::max)(0.0f, quality.SunFlareStarburst);
        flare.Ghosts = (std::max)(0.0f, quality.SunFlareGhosts);
        flare.Halo = (std::max)(0.0f, quality.SunFlareHalo);
        flare.Anamorphic = (std::max)(0.0f, quality.SunFlareAnamorphic);
        flare.Blades = static_cast<float>(std::clamp(quality.SunFlareBlades, 4, 12));
        // 絞りはセンサーに固定されているので、光芒とゴーストの向きはカメラを回しても画面上で変わらない
        // （羽根の頂点の 1 つを真上に置く）
        flare.Rotation = XM_PIDIV2;
        // 円盤の半径：視半径を投影の縦の拡大率で UV（画面の高さ基準）へ。遮蔽のサンプルが 1 ピクセルに
        // 集まらないよう、最低 1.5 ピクセルは取る
        XMFLOAT4X4 projectionMatrix;
        XMStoreFloat4x4(&projectionMatrix, projection);
        const float discRadius = tanf(angularRadius) * fabsf(projectionMatrix._22) * 0.5f;
        flare.DiscRadius = (std::max)(discRadius, 1.5f / static_cast<float>((std::max)(s_Height, 1u)));
        return flare;
    }

    // 大気シミュレーションの太陽（最初の Sun の平行光）
    static FlareSourceConstants ComputeSunFlare(const RenderQuality::Settings& quality)
    {
        if (!quality.SunFlare || quality.SunFlareIntensity <= 0.0f)
        {
            return EmptyFlareSource();
        }
        const auto suns = World::GetView<SunComponent, LightComponent>();
        if (suns.empty())
        {
            return EmptyFlareSource();
        }
        const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(*suns.begin());
        if (!light.IsActive || light.Type != LightType::Directional || light.Intensity <= 0.0f)
        {
            return EmptyFlareSource();
        }
        XMVECTOR towardSun = XMLoadFloat3(&light.Direction);
        if (XMVectorGetX(XMVector3LengthSq(towardSun)) < 1e-8f)
        {
            return EmptyFlareSource();
        }
        towardSun = XMVector3Normalize(towardSun);
        // 地平線の下では出さない。地平線付近は大気の消散で弱く、色は太陽光の色（夕日は赤）に従う
        const float elevationFade = std::clamp((XMVectorGetY(towardSun) + 0.02f) / 0.08f, 0.0f, 1.0f);
        const XMFLOAT3 color = {light.Color.x * light.Intensity, light.Color.y * light.Intensity,
                                light.Color.z * light.Intensity};
        return ProjectFlareSource(quality, towardSun, kSunAngularRadius, color, elevationFade);
    }

    // 空の月（CelestialLighting.hlsli の VirtualMoonIrradiance と同じ明るさ × 大気の透過率）
    static FlareSourceConstants ComputeMoonFlare(const RenderQuality::Settings& quality)
    {
        const AtmosphereParameters& atmosphere = Atmosphere::GetParameters();
        if (!quality.SunFlare || quality.SunFlareIntensity <= 0.0f || !atmosphere.Enabled || !atmosphere.PhysicalSky)
        {
            return EmptyFlareSource();
        }
        // 月の明るさは太陽の高度で決まる（LightingResources の SkySunDirection と同じ選択規則）
        const XMFLOAT4 cycle = DayNightCycle::GetSunDirection();
        XMFLOAT3 sunDirection = {cycle.x, cycle.y, cycle.z};
        const auto suns = World::GetView<SunComponent, LightComponent>();
        if (!suns.empty())
        {
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(*suns.begin());
            if (light.IsActive && light.Type == LightType::Directional && light.RenderMode == LightRenderMode::Physical)
            {
                sunDirection = light.Direction;
            }
        }
        const float sunLengthSq = XMVectorGetX(XMVector3LengthSq(XMLoadFloat3(&sunDirection)));
        if (sunLengthSq < 1e-8f)
        {
            return EmptyFlareSource();
        }
        const float sunElevationSine = sunDirection.y / sqrtf(sunLengthSq);
        // 薄明で徐々に見え始め、太陽高度が -12 度で夜の明るさに達する
        const float nightVisibility = 1.0f - SmoothStep(-0.2079117f, -0.0174524f, sunElevationSine);
        if (nightVisibility <= 0.0f)
        {
            return EmptyFlareSource();
        }
        float altitude = 2.0f;
        const EntityID camera = Camera::GetCameraEntity();
        if (camera != g_kINVALID_ENTITY && ComponentManager::HasComponent<TransformComponent>(camera))
        {
            altitude = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position.y;
        }
        const XMFLOAT3 transmission = CelestialAtmosphereTransmission(altitude, kMoonDirection);
        const XMFLOAT3 color = {0.55f * nightVisibility * transmission.x, 0.65f * nightVisibility * transmission.y,
                                0.80f * nightVisibility * transmission.z};
        return ProjectFlareSource(quality, XMLoadFloat3(&kMoonDirection), kMoonAngularRadius, color, 1.0f);
    }

    static bool InitializeBloom(ID3D12Device* device)
    {
        CD3DX12_DESCRIPTOR_RANGE ranges[2];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, kBloomSrvCount, 0, 0, 0);
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0, 0, kBloomSrvCount);
        CD3DX12_ROOT_PARAMETER parameters[5];
        parameters[0].InitAsConstants(sizeof(BloomConstants) / 4, 0);
        parameters[1].InitAsDescriptorTable(2, ranges);
        parameters[2].InitAsConstants(sizeof(FlareSourceConstants) / 4, 1); // 太陽のレンズフレア（b1）
        parameters[3].InitAsConstants(sizeof(FlareSourceConstants) / 4, 2); // 月のレンズフレア（b2）
        parameters[4].InitAsConstantBufferView(3); // 55 DWORD total including the shared weather CBV.
        const CD3DX12_STATIC_SAMPLER_DESC sampler(0, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                                  D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP);
        const CD3DX12_ROOT_SIGNATURE_DESC root(_countof(parameters), parameters, 1, &sampler);
        ComPtr<ID3DBlob> blob, errors;
        if (FAILED(D3D12SerializeRootSignature(&root, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)) ||
            FAILED(PersistentPsoCache::CreateRootSignature(device, 0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                               IID_PPV_ARGS(&s_BloomRoot))))
        {
            return false;
        }

        const struct
        {
            const char* Entry;
            ComPtr<ID3D12PipelineState>* Pipeline;
            bool Optional = false;
        } entries[] = {{"BloomDownsample", &s_BloomDownPso},
                       {"BloomUpsample", &s_BloomUpPso},
                       {"BloomCombine", &s_BloomCombinePso},
                       {"BloomVisibility", &s_BloomVisibilityPso, true},
                       {"BloomCombineCached", &s_BloomCombineCachedPso, true}};

        for (const auto& entry : entries)
        {
            blob.Reset();
            errors.Reset();
            // 対応 GPU ではダウン/アップサンプルのフィルター演算をネイティブ 16bit で行う（非対応時は従来どおり）。
            bool native16 = false;
            if (FAILED(Shader16Bit::CompileFromFile(L"shader/hlsl/BloomCS.hlsl", nullptr, entry.Entry, "cs_6_0",
                                                    D3DCOMPILE_OPTIMIZATION_LEVEL3, &blob, &errors, &native16)))
            {
                WriteGraphicsLog("Bloom: %s compile failed: %s\n", entry.Entry,
                                 errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                if (entry.Optional) continue;
                return false;
            }
            WriteGraphicsLog("Bloom: %s compiled (%s)\n", entry.Entry, native16 ? "native 16bit" : "32bit");
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = s_BloomRoot.Get();
            desc.CS = CD3DX12_SHADER_BYTECODE(blob.Get());
            if (FAILED(
                    PersistentPsoCache::Compute(device, desc, *entry.Pipeline)))
            {
                if (entry.Optional) continue;
                return false;
            }
        }
        if (s_BloomVisibilityPso && s_BloomCombineCachedPso)
        {
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 1, 1, 1);
            if (!CreateTexture(s_FlareVisibility, desc, L"Bloom per-view flare visibility"))
                WriteGraphicsLog("Bloom: optional visibility storage unavailable; using per-group reduction");
        }
        D3D12_DESCRIPTOR_HEAP_DESC heap{};
        heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        heap.NumDescriptors = kBloomTablesPerFrame * kBloomTableSize * kFrames;
        if (!CreateBuffer(s_WeatherBloomConstants, kWeatherBloomStride * kFrames, D3D12_HEAP_TYPE_UPLOAD,
                          L"Weather world effects constants"))
        {
            // Keep the legacy bloom/near precipitation path usable if this optional allocation fails.
            WriteGraphicsLog("Weather world effects constant allocation failed");
        }
        else
        {
            const D3D12_RANGE noRead{0, 0};
            if (FAILED(s_WeatherBloomConstants->Map(0, &noRead, reinterpret_cast<void**>(&s_MappedWeatherBloomConstants))))
            {
                s_MappedWeatherBloomConstants = nullptr;
            }
        }
        return SUCCEEDED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&s_BloomHeap)));
    }

    static bool EnsureBloomTargets()
    {
        const UINT width = (std::max)(1u, s_Width / 2), height = (std::max)(1u, s_Height / 2);
        UINT levels =
            static_cast<UINT>(std::clamp(RenderQuality::Get().BloomLevels, 2, static_cast<int>(kMaxBloomLevels)));
        while (levels > 1 && ((width >> (levels - 1)) < 4 || (height >> (levels - 1)) < 4))
        {
            --levels;
        }
        if (s_BloomDown && s_BloomWidth == width && s_BloomHeight == height && s_BloomLevels == levels)
        {
            return true;
        }
        if (s_BloomDown && !GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        const auto desc =
            CD3DX12_RESOURCE_DESC::Tex2D(DXGI_FORMAT_R16G16B16A16_FLOAT, width, height, 1, static_cast<UINT16>(levels));
        if (!CreateTexture(s_BloomDown, desc, L"Bloom Downsample Chain") ||
            !CreateTexture(s_BloomUp, desc, L"Bloom Upsample Chain"))
        {
            s_BloomDown.Reset();
            s_BloomUp.Reset();
            return false;
        }
        s_BloomWidth = width;
        s_BloomHeight = height;
        s_BloomLevels = levels;
        return true;
    }

    static ID3D12Resource* BloomResultResource()
    {
        // With one mip, no upsample pass runs; mip 0 is only written to Down.
        return s_BloomLevels == 1 ? s_BloomDown.Get() : s_BloomUp.Get();
    }

    static D3D12_CPU_DESCRIPTOR_HANDLE BloomCpu(UINT index)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(s_BloomHeap->GetCPUDescriptorHandleForHeapStart(), index, s_Increment);
    }

    static D3D12_GPU_DESCRIPTOR_HANDLE BloomGpu(UINT index)
    {
        return CD3DX12_GPU_DESCRIPTOR_HANDLE(s_BloomHeap->GetGPUDescriptorHandleForHeapStart(), index, s_Increment);
    }

    // srvs は最大 kBloomSrvCount 個（リソース、ミップ。nullptr は null 記述子）。GPU テーブルのハンドルを返す。
    static D3D12_GPU_DESCRIPTOR_HANDLE WriteBloomTable(UINT table,
                                                       std::initializer_list<std::pair<ID3D12Resource*, UINT>> srvs,
                                                       ID3D12Resource* uav, UINT uavMip)
    {
        const UINT base = table * kBloomTableSize;
        UINT index = 0;
        for (const auto& srv : srvs)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = srv.first ? srv.first->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
            {
                desc.Format = DXGI_FORMAT_R32_FLOAT;
            }
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MostDetailedMip = srv.first ? srv.second : 0;
            desc.Texture2D.MipLevels = 1;
            s_Device->CreateShaderResourceView(srv.first, &desc, BloomCpu(base + index));
            ++index;
        }
        for (; index < kBloomSrvCount; ++index)
        {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = index == 3 ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            s_Device->CreateShaderResourceView(nullptr, &desc, BloomCpu(base + index));
        }
        D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
        desc.Format = uav->GetDesc().Format;
        desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipSlice = uavMip;
        s_Device->CreateUnorderedAccessView(uav, nullptr, &desc, BloomCpu(base + kBloomSrvCount));
        return BloomGpu(base);
    }

    static UINT BindWeatherBloom(ID3D12GraphicsCommandList* commands, UINT slot)
    {
        // All root descriptors must be initialized even if the branch is inactive.
        const auto address = s_WeatherBloomConstants ? s_WeatherBloomConstants->GetGPUVirtualAddress() + slot * kWeatherBloomStride
                                                     : s_Constants->GetGPUVirtualAddress() + slot * kConstantStride;
        commands->SetComputeRootConstantBufferView(4, address);
        const UINT flags = RenderQuality::GetWeatherWorldFlags();
        if (!flags || !s_WeatherBloomConstants) return 0;
        const auto camera = Camera::GetCameraEntity();
        if (camera == g_kINVALID_ENTITY || !ComponentManager::HasComponent<CameraComponent>(camera) ||
            !ComponentManager::HasComponent<TransformComponent>(camera)) return 0;
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(camera, view, projection);
        // Remove camera translation before inverting: avoid losing local precision at planetary coordinates.
        view.r[3] = XMVectorSet(0, 0, 0, 1);
        XMFLOAT4X4 projectionData;
        XMStoreFloat4x4(&projectionData, projection);
        const bool ortho = std::abs(projectionData._44) > 0.5f;
        XMVECTOR determinant;
        const XMMATRIX inv = XMMatrixInverse(&determinant, view * projection);
        if (!std::isfinite(XMVectorGetX(determinant)) || XMVectorGetX(determinant) == 0) return 0;
        WeatherBloomConstants data{};
        XMStoreFloat4x4(&data.InvRelativeViewProjection, XMMatrixTranspose(inv));
        data.RaySettings = {RenderQuality::GetWeatherMetersPerUnit(), ortho ? 1.0f : 0.0f,
                            RenderQuality::GetWeatherGroundRelative(), RenderQuality::GetWeatherCloudRelative()};
        const auto& weather = RenderQuality::GetWeatherSample();
        const auto& band = weather.Band;
        data.BandA = {band.FieldA[0], band.FieldA[1], band.FieldA[2], band.FieldA[3]};
        data.BandB = {band.FieldB[0], band.FieldB[1], band.FieldB[2], band.FieldB[3]};
        data.Seed = band.Identity[0]; data.Cell = band.Identity[1];
        data.FallDriftMeters = std::hypot(weather.RegionalWindX, weather.RegionalWindZ) * 18.0f;
        const float pixelHalf = 1.0f / ((std::max)(1u, s_Height) * (std::max)(0.000001f, std::abs(projectionData._22)));
        data.PixelCone = ortho ? -pixelHalf * data.RaySettings.x : pixelHalf;
        const float daylight = std::clamp(DayNightCycle::GetDaylight(), 0.0f, 1.0f);
        const float light = (0.015f + 0.65f * daylight) * (1.0f - 0.3f * weather.CloudCoverage);
        data.RainRadiance = {light * 0.72f, light * 0.84f, light, 0};
        const auto observer = RenderQuality::GetWeatherObserverWorld();
        const auto cameraPosition = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
        const float unit = data.RaySettings.x;
        data.ObserverDeltaM = {float((double(cameraPosition.x) - observer.x) * unit),
                               float((double(cameraPosition.y) - observer.y) * unit),
                               float((double(cameraPosition.z) - observer.z) * unit), 0};
        data.Lightning = RenderQuality::GetWeatherLightning();
        if (!s_MappedWeatherBloomConstants)
        {
            return 0;
        }
        const SIZE_T offset = slot * kWeatherBloomStride;
        memcpy(s_MappedWeatherBloomConstants + offset, &data, sizeof(data));
        return flags;
    }

    static UINT BloomMipSize(UINT size, UINT mip)
    {
        return (std::max)(1u, size >> mip);
    }

    static void RecordBloomDown(ID3D12GraphicsCommandList* commands, UINT tableBase, ID3D12Resource* input,
                                BloomConstants& constants, UINT downLevels)
    {
        // 縮小ミップチェーン。
        commands->SetPipelineState(s_BloomDownPso.Get());
        if (downLevels == s_BloomLevels)
        {
            Barrier(commands, s_BloomDown.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
        else
        {
            // LensFlare alone reads at most down mip 2. Deeper mips stay in kRead.
            D3D12_RESOURCE_BARRIER begin[kMaxBloomLevels];
            for (UINT mip = 0; mip < downLevels; ++mip)
            {
                begin[mip] = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_BloomDown.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, mip);
            }
            commands->ResourceBarrier(downLevels, begin);
        }
        for (UINT level = 0; level < downLevels; ++level)
        {
            // ミップごとに遷移する。入力ミップは読み取り状態、出力ミップは UAV のままにする。
            const bool first = level == 0;
            if (!first)
            {
                const auto toRead = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_BloomDown.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead, level - 1);
                commands->ResourceBarrier(1, &toRead);
            }
            constants.DestinationWidth = BloomMipSize(s_BloomWidth, level);
            constants.DestinationHeight = BloomMipSize(s_BloomHeight, level);
            constants.SourceWidth = first ? s_Width : BloomMipSize(s_BloomWidth, level - 1);
            constants.SourceHeight = first ? s_Height : BloomMipSize(s_BloomHeight, level - 1);
            constants.FirstLevel = first ? 1u : 0u;
            constants.Flags = first ? 0u : kBloomBoundedMipInput;
            commands->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
            commands->SetComputeRootDescriptorTable(
                1, WriteBloomTable(tableBase + level, {{first ? input : s_BloomDown.Get(), first ? 0u : level - 1}},
                                   s_BloomDown.Get(), level));
            commands->Dispatch((constants.DestinationWidth + 7) / 8, (constants.DestinationHeight + 7) / 8, 1);
        }
        const auto lastToRead = CD3DX12_RESOURCE_BARRIER::Transition(
            s_BloomDown.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead, downLevels - 1);
        commands->ResourceBarrier(1, &lastToRead);
    }

    static void RecordBloomUp(ID3D12GraphicsCommandList* commands, UINT tableBase, BloomConstants& constants)
    {
        // Preserve the same geometric weights without storing an unbounded sum in FP16.
        commands->SetPipelineState(s_BloomUpPso.Get());
        constants.Flags = kBloomBoundedMipInput; // Both SRVs are earlier, finite-clamped mip outputs.
        Barrier(commands, s_BloomUp.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        float coarseWeight = 1.0f;
        for (int level = static_cast<int>(s_BloomLevels) - 2; level >= 0; --level)
        {
            const bool coarsest = level == static_cast<int>(s_BloomLevels) - 2;
            if (!coarsest)
            {
                const auto toRead = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_BloomUp.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead, level + 1);
                commands->ResourceBarrier(1, &toRead);
            }
            constants.DestinationWidth = BloomMipSize(s_BloomWidth, level);
            constants.DestinationHeight = BloomMipSize(s_BloomHeight, level);
            constants.SourceWidth = BloomMipSize(s_BloomWidth, level + 1);
            constants.SourceHeight = BloomMipSize(s_BloomHeight, level + 1);
            const float coarseContribution = constants.Radius * coarseWeight;
            coarseWeight = 1.0f + coarseContribution;
            constants.Normalization = coarseContribution / coarseWeight;
            commands->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
            commands->SetComputeRootDescriptorTable(
                1, WriteBloomTable(tableBase + kMaxBloomLevels + level,
                                   {{s_BloomDown.Get(), static_cast<UINT>(level)},
                                    {coarsest ? s_BloomDown.Get() : s_BloomUp.Get(), static_cast<UINT>(level + 1)}},
                                   s_BloomUp.Get(), level));
            commands->Dispatch((constants.DestinationWidth + 7) / 8, (constants.DestinationHeight + 7) / 8, 1);
        }
        // 未書き込みの最粗ミップ以外は読み取り状態になっているため、
        // リソース全体を再び読み取り可能な状態にそろえる。
        D3D12_RESOURCE_BARRIER endBarriers[2]{};
        UINT endBarrierCount = 0;
        endBarriers[endBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
            s_BloomUp.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead, 0);
        if (s_BloomLevels > 1)
        {
            endBarriers[endBarrierCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                s_BloomUp.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead, s_BloomLevels - 1);
        }
        commands->ResourceBarrier(endBarrierCount, endBarriers);
    }

    // ミップチェーンのブルーム、レンズフレア、雨雪を合成し、結果のテクスチャを返す。
    // 結果は入力に使わなかった Post テクスチャに置き、全テクスチャをシェーダー読み取り状態にする。
    static ID3D12Resource* ExecuteBloom(ID3D12GraphicsCommandList* commands, UINT slot, ID3D12Resource* input,
                                        ID3D12Resource* depth, bool dualBloom, bool postProcessEnabled)
    {
        const auto& quality = RenderQuality::Get();
        ID3D12Resource* output = input == s_PostA.Get() ? s_PostB.Get() : s_PostA.Get();
        const UINT tableBase = slot * kBloomTablesPerFrame;
        ID3D12DescriptorHeap* heaps[] = {s_BloomHeap.Get()};
        commands->SetDescriptorHeaps(1, heaps);
        commands->SetComputeRootSignature(s_BloomRoot.Get());
        const UINT worldWeatherFlags = BindWeatherBloom(commands, slot);
        BloomConstants constants{};
        {
            // b1 / b2 は合成パスだけが使うが、ルート引数は全ディスパッチで初期化しておく（デバッグレイヤー対策）
            const FlareSourceConstants noFlare{};
            commands->SetComputeRoot32BitConstants(2, sizeof(noFlare) / 4, &noFlare, 0);
            commands->SetComputeRoot32BitConstants(3, sizeof(noFlare) / 4, &noFlare, 0);
        }
        constants.Threshold = (std::max)(0.0f, quality.BloomThreshold);
        constants.Radius = std::clamp(quality.BloomRadius, 0.0f, 1.0f);
        // Only t1 (dual bloom) and t2 (Chapman ghost flare) read the pyramid.
        // Weather, diffusion and celestial flares combine directly from their own inputs.
        const bool lensFlareEnabled = postProcessEnabled && quality.LensFlare;
        const UINT downLevels = dualBloom ? s_BloomLevels : lensFlareEnabled ? (std::min)(3u, s_BloomLevels) : 0u;
        if (downLevels)
        {
            RecordBloomDown(commands, tableBase, input, constants, downLevels);
        }
        if (dualBloom && s_BloomLevels > 1)
        {
            RecordBloomUp(commands, tableBase, constants);
        }
        // 合成。
        const bool weather = quality.WeatherEnabled;
        constants.DestinationWidth = s_Width;
        constants.DestinationHeight = s_Height;
        // The combine shader does not use SourceSize today. Keep the logical base-mip
        // extent valid even on combine-only frames, which may never allocate the pyramid.
        constants.SourceWidth = (std::max)(1u, s_Width / 2);
        constants.SourceHeight = (std::max)(1u, s_Height / 2);
        constants.Intensity = dualBloom ? std::clamp(quality.BloomIntensity, 0.0f, 1.0f) : 0.0f;
        constants.Normalization = 1.0f; // The upsample pyramid already stores normalized colors.
        constants.FlareIntensity = lensFlareEnabled ? (std::max)(0.0f, quality.LensFlareIntensity) : 0.0f;
        constants.FlareHalo = lensFlareEnabled ? (std::max)(0.0f, quality.LensFlareHalo) : 0.0f;
        constants.RainIntensity = weather ? std::clamp(RenderQuality::GetScreenRain(), 0.0f, 1.0f) : 0.0f;
        constants.SnowIntensity = weather ? std::clamp(RenderQuality::GetScreenSnow(), 0.0f, 1.0f) : 0.0f;
        static float s_Time = 0.0f;
        s_Time = fmodf(s_Time + std::clamp(World::GetRawDeltaTime(), 0.0f, 0.25f), 3600.0f);
        constants.Time = s_Time;
        constants.WindX = RenderQuality::GetEffectiveWindX();
        constants.FirstLevel = 0;
        FlareSourceConstants sunFlare{};
        FlareSourceConstants moonFlare{};
        if (postProcessEnabled)
        {
            sunFlare = ComputeSunFlare(quality);
            moonFlare = ComputeMoonFlare(quality);
        }
        // 雲の遮蔽：このフレームに描いた雲の透過率（A）を、太陽・月の円盤上でサンプリングする
        ID3D12Resource* cloud = nullptr;
        if (sunFlare.Visible > 0.0f || moonFlare.Visible > 0.0f || worldWeatherFlags)
        {
            cloud = CloudRenderer::GetRenderedCloudResource(slot);
        }
        const bool diffusion = postProcessEnabled && quality.Diffusion && quality.DiffusionAmount > 0.001f;
        constants.DiffusionAmount = diffusion ? std::clamp(quality.DiffusionAmount, 0.0f, 1.0f) : 0.0f;
        // 1080p 換算の半径を出力解像度に合わせる（解像度が変わってもにじみの見た目が同じ）
        constants.DiffusionRadius = std::clamp(quality.DiffusionRadius, 1.0f, 24.0f) * static_cast<float>(s_Height) / 1080.0f;
        constants.Flags = (dualBloom ? 1u : 0u) | (lensFlareEnabled ? 2u : 0u) |
                          (constants.RainIntensity > 0.001f ? 4u : 0u) | (constants.SnowIntensity > 0.001f ? 8u : 0u) |
                          (sunFlare.Visible > 0.0f ? 16u : 0u) | (diffusion ? 32u : 0u) |
                          (moonFlare.Visible > 0.0f ? 64u : 0u) | (cloud ? 128u : 0u) | worldWeatherFlags;
        // Avoid an extra dispatch for tiny targets and when neither celestial flare is visible.
        // Recompute per invocation: current view/depth/cloud and b1/b2 must all match.
        const bool cachedFlare = (constants.Flags & (16u | 64u)) && s_FlareVisibility.Get() &&
                                 ((s_Width + 7u) / 8u) * ((s_Height + 7u) / 8u) >= 256u;

        commands->SetComputeRoot32BitConstants(0, sizeof(constants) / 4, &constants, 0);
        commands->SetComputeRoot32BitConstants(2, sizeof(sunFlare) / 4, &sunFlare, 0);
        commands->SetComputeRoot32BitConstants(3, sizeof(moonFlare) / 4, &moonFlare, 0);
        {
            D3D12_RESOURCE_BARRIER combineBegin[3]{};
            UINT combineBeginCount = 0;
            if (cloud)
            {
                // 雲のテクスチャはピクセルシェーダー用の状態にある。コンピュートで読む間だけ広げる
                combineBegin[combineBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloud, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, kRead);
            }
            combineBegin[combineBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                output, kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            if (cachedFlare)
                combineBegin[combineBeginCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    s_FlareVisibility.Get(), kRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            commands->ResourceBarrier(combineBeginCount, combineBegin);
        }
        if (cachedFlare)
        {
            commands->SetPipelineState(s_BloomVisibilityPso.Get());
            commands->SetComputeRootDescriptorTable(
                1, WriteBloomTable(tableBase + 2 * kMaxBloomLevels + 1,
                                   {{nullptr, 0u}, {nullptr, 0u}, {nullptr, 0u}, {depth, 0u}, {cloud, 0u}},
                                   s_FlareVisibility.Get(), 0u));
            commands->Dispatch(1, 1, 1);
            Barrier(commands, s_FlareVisibility.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
        }
        commands->SetPipelineState(cachedFlare ? s_BloomCombineCachedPso.Get() : s_BloomCombinePso.Get());
        const UINT flareMip = lensFlareEnabled ? (std::min)(2u, downLevels - 1) : 0u;
        commands->SetComputeRootDescriptorTable(
            1, WriteBloomTable(tableBase + 2 * kMaxBloomLevels,
                               {{input, 0u},
                                {dualBloom ? BloomResultResource() : nullptr, 0u},
                                {lensFlareEnabled ? s_BloomDown.Get() : nullptr, flareMip},
                                {depth, 0u},
                                {cloud, 0u},
                                {cachedFlare ? s_FlareVisibility.Get() : nullptr, 0u}},
                               output, 0));
        commands->Dispatch((s_Width + 7) / 8, (s_Height + 7) / 8, 1);
        {
            D3D12_RESOURCE_BARRIER combineEnd[2]{};
            UINT combineEndCount = 0;
            combineEnd[combineEndCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                output, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kRead);
            if (cloud)
            {
                combineEnd[combineEndCount++] = CD3DX12_RESOURCE_BARRIER::Transition(
                    cloud, kRead, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            }
            commands->ResourceBarrier(combineEndCount, combineEnd);
        }
        return output;
    }

    static D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(s_Heap->GetCPUDescriptorHandleForHeapStart(), index, s_Increment);
    }

    static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index)
    {
        return CD3DX12_GPU_DESCRIPTOR_HANDLE(s_Heap->GetGPUDescriptorHandleForHeapStart(), index, s_Increment);
    }

    static void Barrier(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                        D3D12_RESOURCE_STATES after)
    {
        const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        commands->ResourceBarrier(1, &barrier);
    }

    static void UavBarrier(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource)
    {
        const auto barrier = CD3DX12_RESOURCE_BARRIER::UAV(resource);
        commands->ResourceBarrier(1, &barrier);
    }

    static bool CreateBuffer(ComPtr<ID3D12Resource>& buffer, UINT64 bytes, D3D12_HEAP_TYPE type, const wchar_t* name)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(type);
        const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes, type == D3D12_HEAP_TYPE_DEFAULT
                                                                   ? D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS
                                                                   : D3D12_RESOURCE_FLAG_NONE);
        const auto state =
            type == D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ : D3D12_RESOURCE_STATE_COMMON;
        if (FAILED(s_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, state), nullptr,
                                                     IID_PPV_ARGS(&buffer))))
        {
            return false;
        }
        buffer->SetName(name);
        return true;
    }

    static bool CreateTexture(ComPtr<ID3D12Resource>& texture, D3D12_RESOURCE_DESC desc, const wchar_t* name)
    {
        desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        if (FAILED(s_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                     D3D12FixBufferState(&heap, &desc, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                                         D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE),
                                                     nullptr, IID_PPV_ARGS(texture.ReleaseAndGetAddressOf()))))
        {
            return false;
        }
        texture->SetName(name);
        return true;
    }

    static inline TransientArena s_Transient;
    static inline bool s_AliasActive = false;
    static inline bool s_AliasRequested = false;
    static inline ComPtr<ID3D12Resource> s_HalfLens[2];
    static inline ComPtr<ID3D12PipelineState> s_ResolveHalf, s_DofHalf, s_UpsampleLens;
    static inline UINT s_HalfWidth = 0, s_HalfHeight = 0;
    static inline DXGI_FORMAT s_HalfFormat = DXGI_FORMAT_UNKNOWN;
    static inline bool s_HalfTried = false, s_HalfActive = false;

    static inline ComPtr<ID3D12PipelineState> s_DofTiled;

    static float EffectiveDofRadius()
    {
        const Settings& settings = s_Settings;
        float dofRadius = std::clamp(settings.MaxBlurPixels, 1.0f, 48.0f);
        if (settings.ScaleDofWithResolution)
        {
            // Both lens passes measure their sample offsets in full-resolution pixels.
            dofRadius *= static_cast<float>(s_Height) / 1080.0f;
        }
        return dofRadius;
    }

    static void InitializeOptionalTiledDof()
    {
        // Build-time SM6.0 shader. Loading/creating the optional PSO alongside
        // the other passes avoids first-use compilation on the render thread.
        ComPtr<ID3DBlob> code;
        if (SUCCEEDED(D3DReadFileToBlob(L"shader/hlsl/build/DofCooperativeGeometryCS.cso", &code)) && code)
        {
            D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
            desc.pRootSignature = s_Root.Get();
            desc.CS = {code->GetBufferPointer(), code->GetBufferSize()};
            if (FAILED(PersistentPsoCache::Compute(s_Device.Get(), desc, s_DofTiled)))
            {
                s_DofTiled.Reset();
            }
        }
    }

    static bool UseTiledDof(float radius)
    {
        // Wide or tiny views and older shader packages retain the legacy path.
        return s_DofTiled && s_Width >= 32 && s_Height >= 32 && radius > 0.0f && radius <= 12.0f;
    }

    static HRESULT CompileEffectsShader(const char* entry, ID3DBlob** code, ID3DBlob** errors)
    {
        // 動的分岐だけでは FogInject に DXR 1.1 の要件が残る。非 DXR 時は起動時と
        // 遅延生成のレンズ用 PSO を含めて SM 6.0 とし、Bindless 時の昇格は DXC 側に任せる。
        const bool rayQuery = Raytracing::IsAvailable();
        const D3D_SHADER_MACRO raster[] = {{"FOG_NO_RAY_QUERY", "1"}, {nullptr, nullptr}};
        return D3DCompileFromFile(L"shader/hlsl/AdvancedEffectsCS.hlsl", rayQuery ? nullptr : raster,
                                  D3D_COMPILE_STANDARD_FILE_INCLUDE, entry, rayQuery ? "cs_6_5" : "cs_6_0",
                                  D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, code, errors);
    }

    static bool EnsureHalfLens()
    {
        if (!s_HalfTried)
        {
            s_HalfTried = true;
            auto compile = [](const char* entry, ComPtr<ID3D12PipelineState>& pso) {
                ComPtr<ID3DBlob> code, errors;
                if (FAILED(CompileEffectsShader(entry, &code, &errors)))
                {
                    WriteGraphicsLog("Half lens %s: %s\n", entry,
                                     errors ? static_cast<const char*>(errors->GetBufferPointer()) : "");
                    return false;
                }
                D3D12_COMPUTE_PIPELINE_STATE_DESC d{};
                d.pRootSignature = s_Root.Get();
                d.CS = {code->GetBufferPointer(), code->GetBufferSize()};
                return SUCCEEDED(PersistentPsoCache::Compute(s_Device.Get(), d, pso));
            };
            if (!compile("ResolveHalf", s_ResolveHalf) || !compile("DofHalf", s_DofHalf) ||
                !compile("UpsampleLens", s_UpsampleLens))
            {
                s_ResolveHalf.Reset();
                s_DofHalf.Reset();
                s_UpsampleLens.Reset();
            }
        }
        if (!s_ResolveHalf || !s_DofHalf || !s_UpsampleLens)
        {
            return false;
        }
        const UINT width = (s_Width + 1) / 2, height = (s_Height + 1) / 2;
        if (s_HalfLens[0] && s_HalfLens[1] && s_HalfWidth == width && s_HalfHeight == height &&
            s_HalfFormat == s_Format)
        {
            return true;
        }
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        ComPtr<ID3D12Resource> a, b;
        const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(s_Format, width, height, 1, 1);
        if (!CreateTexture(a, desc, L"Half Motion Blur") || !CreateTexture(b, desc, L"Half DOF"))
        {
            return false;
        }
        s_HalfLens[0] = a;
        s_HalfLens[1] = b;
        s_HalfWidth = width;
        s_HalfHeight = height;
        s_HalfFormat = s_Format;
        return true;
    }

    static bool EnsureTargets(UINT width, UINT height, DXGI_FORMAT format)
    {
        const UINT tile = static_cast<UINT>(std::clamp(s_Settings.FroxelTileSize, 4, 32));
        const XMUINT3 froxels = {(std::max)(1u, (width + tile - 1) / tile), (std::max)(1u, (height + tile - 1) / tile),
                                 static_cast<UINT>(std::clamp(s_Settings.FroxelSliceCount, 16, 128))};
        const bool aliasRequested = (GpuMemoryBudget::Options.Enabled && GpuMemoryBudget::Options.TransientAliasing) ||
                                    ReadEnvironmentFlagOnce("DX12_TRANSIENT_ALIAS");
        const bool sceneChanged =
            width != s_Width || height != s_Height || format != s_Format || aliasRequested != s_AliasRequested;
        const bool froxelChanged =
            FogPassNeeded() &&
            (froxels.x != s_FroxelExtent.x || froxels.y != s_FroxelExtent.y || froxels.z != s_FroxelExtent.z);
        if (!sceneChanged && !froxelChanged)
        {
            return true;
        }
        // 先行フレームが古いテクスチャを参照している可能性がある。
        if (!GraphicsDevice::WaitForGpuIdle())
        {
            return false;
        }
        if (sceneChanged)
        {
            const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, 1, 1);
            if (!CreateTexture(s_PostA, desc, L"AdvancedEffects Post A") ||
                !CreateTexture(s_PostB, desc, L"AdvancedEffects Post B"))
            {
                return false;
            }
            const bool alias = (GpuMemoryBudget::Options.Enabled && GpuMemoryBudget::Options.TransientAliasing) ||
                               ReadEnvironmentFlagOnce("DX12_TRANSIENT_ALIAS");
            if (s_AliasActive)
            {
                s_Histogram.Reset();
            }
            s_AliasActive = false;
            s_Transient.Reset();
            if (alias)
            {
                RenderGraph graph;
                auto histogramDesc =
                    CD3DX12_RESOURCE_DESC::Buffer(64 * sizeof(UINT), D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
                auto postDesc = desc;
                postDesc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
                const auto histogram = graph.CreateTransientResource("Exposure histogram", histogramDesc,
                                                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                const auto post = graph.CreateTransientResource("Lens post output", postDesc,
                                                                D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                                                    D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
                graph.AddPass(
                    "Histogram",
                    [&](auto& b) {
                        b.Write(histogram, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    },
                    [](auto*) {
                    });
                graph.AddPass(
                    "Exposure",
                    [&](auto& b) {
                        b.Read(histogram, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    },
                    [](auto*) {
                    });
                graph.AddPass(
                    "Lens output",
                    [&](auto& b) {
                        b.Write(post, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                    },
                    [](auto*) {
                    });
                if (graph.Compile() && graph.AllocateTransients(s_Device.Get(), s_Transient))
                {
                    s_Histogram = graph.GetResource(histogram);
                    s_PostB = graph.GetResource(post);
                    s_AliasActive = true;
                }
            }
            if (!s_Histogram &&
                !CreateBuffer(s_Histogram, 64 * sizeof(UINT), D3D12_HEAP_TYPE_DEFAULT, L"AdvancedEffects Histogram"))
            {
                return false;
            }
            s_AliasRequested = aliasRequested;
            s_Width = width;
            s_Height = height;
            s_Format = format;
        }
        if (froxelChanged)
        {
            const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16G16B16A16_FLOAT, froxels.x, froxels.y,
                                                           static_cast<UINT16>(froxels.z), 1);
            if (!CreateTexture(s_Froxels[0], desc, L"Froxel Fog Medium 0") ||
                !CreateTexture(s_Froxels[1], desc, L"Froxel Fog Medium 1") ||
                !CreateTexture(s_Integrated, desc, L"Froxel Fog Integrated"))
            {
                return false;
            }
            s_FroxelExtent = froxels;
            s_FogHistoryValid = false;
        }
        return true;
    }

    static void WriteDescriptors(UINT slot, ID3D12Resource* scene, ID3D12Resource* depth, ID3D12Resource* velocity,
                                 UINT current, ID3D12Resource* shadowMap, ID3D12Resource* postInput)
    {
        const UINT base = slot * kDescriptorsPerFrame;
        const auto srv2D = [&](ID3D12Resource* resource, UINT index) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = resource ? resource->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (desc.Format == DXGI_FORMAT_R32_TYPELESS)
            {
                desc.Format = DXGI_FORMAT_R32_FLOAT;
            }
            if (desc.Format == DXGI_FORMAT_R24G8_TYPELESS)
            {
                desc.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
            }
            if (desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS)
            {
                desc.Format = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
            }
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2D.MipLevels = 1;
            s_Device->CreateShaderResourceView(resource, &desc, Cpu(base + index));
        };
        for (UINT index = 0; index < 2; ++index)
        {
            auto* resource = s_HalfActive ? s_HalfLens[index].Get() : nullptr;
            D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
            srv.Format = s_Format;
            srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
            srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            srv.Texture2D.MipLevels = 1;
            s_Device->CreateShaderResourceView(resource, &srv, Cpu(base + kHalfSrvOffset + index));
            D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
            uav.Format = s_Format;
            uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            s_Device->CreateUnorderedAccessView(resource, nullptr, &uav, Cpu(base + kHalfUavOffset + index));
        }
        const auto srv3D = [&](ID3D12Resource* resource, UINT index) {
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture3D.MipLevels = 1;
            s_Device->CreateShaderResourceView(resource, &desc, Cpu(base + index));
        };
        const auto uavTexture = [&](ID3D12Resource* resource, UINT index, bool volume) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.Format = resource ? resource->GetDesc().Format : DXGI_FORMAT_R16G16B16A16_FLOAT;
            if (volume)
            {
                desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
                desc.Texture3D.WSize = resource ? resource->GetDesc().DepthOrArraySize : 1;
            }
            else
            {
                desc.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
            }
            s_Device->CreateUnorderedAccessView(resource, nullptr, &desc, Cpu(base + kSrvCount + index));
        };
        const auto uavBuffer = [&](ID3D12Resource* resource, UINT index, UINT elements) {
            D3D12_UNORDERED_ACCESS_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_UNKNOWN;
            desc.ViewDimension = D3D12_UAV_DIMENSION_BUFFER;
            desc.Buffer.NumElements = elements;
            desc.Buffer.StructureByteStride = 4;
            s_Device->CreateUnorderedAccessView(resource, nullptr, &desc, Cpu(base + kSrvCount + index));
        };
        srv2D(scene, 0);
        srv2D(depth, 1);
        srv2D(velocity, 2);
        srv3D(s_Froxels[current ^ 1u].Get(), 3);
        srv3D(s_Froxels[current].Get(), 4);
        srv3D(s_Integrated.Get(), 5);
        srv2D(postInput, 6);
        srv2D(s_PostB.Get(), 7);
        {
            // t8：気体場の凝縮物の消散係数。気体場がなければ null ビュー。
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R16_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture3D.MipLevels = 1;
            s_Device->CreateShaderResourceView(GasVolumeTexture::Resource(), &desc, Cpu(base + 8));
        }
        {
            // t9：不使用時も Texture2DArray 型の null SRV。深度は通常の Z（クリア値 1）。
            D3D12_SHADER_RESOURCE_VIEW_DESC desc{};
            desc.Format = DXGI_FORMAT_R32_FLOAT;
            desc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2DARRAY;
            desc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
            desc.Texture2DArray.ArraySize = shadowMap ? shadowMap->GetDesc().DepthOrArraySize : 1;
            desc.Texture2DArray.MipLevels = 1;
            s_Device->CreateShaderResourceView(shadowMap, &desc, Cpu(base + 9));
        }
        uavTexture(s_Froxels[current].Get(), 0, true);
        uavTexture(s_Integrated.Get(), 1, true);
        uavTexture(s_PostA.Get(), 2, false);
        uavTexture(s_PostB.Get(), 3, false);
        uavBuffer(s_Histogram.Get(), 4, 64);
        uavBuffer(s_Exposure.Get(), 5, kExposureFloats);
    }

    static UINT UploadLights(UINT slot, bool* useShadowMap = nullptr)
    {
        FogLight lights[kMaxLights]{};
        const EntityID sun = LightingResources::GetCurrentSkySunEntity();
        const EntityID shotCamera = Camera::GetCameraEntity();
        const auto tryPack = [&](EntityID entity, FogLight& entry) {
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            if (!light.IsActiveForCamera(shotCamera) || light.Type == LightType::Capsule ||
                light.RenderMode != LightRenderMode::Physical || light.Intensity <= 0.0f)
            {
                return false;
            }
            if (s_MegaLightsFog && MegaLights::IsEntityInGrid(entity))
            {
                return false; // M6：MegaLights 側で評価
            }
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            XMFLOAT3 direction;
            XMStoreFloat3(&direction, XMVector3Normalize(XMLoadFloat3(&light.Direction)));
            entry.PositionType = {transform.Position.x, transform.Position.y, transform.Position.z,
                                  static_cast<float>(light.Type)};
            entry.DirectionRange = {direction.x, direction.y, direction.z, light.Range};
            entry.Color = {light.Color.x * light.Intensity, light.Color.y * light.Intensity,
                           light.Color.z * light.Intensity, PackLightExtra(light).z};
            entry.Extras = {cosf(XMConvertToRadians(light.InnerAngle)), cosf(XMConvertToRadians(light.OuterAngle)),
                            static_cast<float>(light.CastShadow),
                            entity == sun && light.Type == LightType::Directional ? 1.0f : 0.0f};
            entry.IesProfile = LightingResources::GetIesProfileParameters(light);
            if (useShadowMap && light.Type == LightType::Directional && light.CastShadow)
            {
                entry.IesProfile.z = static_cast<float>(LightingResources::GetCurrentDirectionalShadowSlot(entity));
            }
            return true;
        };

        UINT count = 0;
        bool sunPacked = false;
        for (EntityID entity : World::GetView<LightComponent, TransformComponent>())
        {
            if (!tryPack(entity, lights[count]))
            {
                continue;
            }
            sunPacked |= entity == sun;
            if (++count == kMaxLights)
            {
                break;
            }
        }
        // Keep order unless the selected sun missed the fog budget. Replace the last
        // local light (last slot if all directional), never scan the rest of the scene.
        // tryPack rejects before writing, e.g. when the sun has zero intensity.
        if (count == kMaxLights && !sunPacked && sun != g_kINVALID_ENTITY &&
            ComponentManager::HasComponent<SunComponent>(sun) && ComponentManager::HasComponent<LightComponent>(sun) &&
            ComponentManager::HasComponent<TransformComponent>(sun) &&
            ComponentManager::GetComponentUnchecked<LightComponent>(sun).Type == LightType::Directional)
        {
            UINT slotToReplace = kMaxLights - 1;
            for (UINT i = kMaxLights; i > 0; --i)
            {
                if (lights[i - 1].PositionType.w != static_cast<float>(LightType::Directional))
                {
                    slotToReplace = i - 1;
                    break;
                }
            }
            tryPack(sun, lights[slotToReplace]);
        }
        if (s_MappedLights)
        {
            memcpy(s_MappedLights + slot * kLightStride, lights, sizeof(lights));
        }
        else
        {
            return 0; // 前フレームの影スロットを新しいマップに適用しない
        }
        if (useShadowMap)
        {
            // 太陽を予算内へ戻す際に末尾の平行光源を置換することもある。最終リストだけを判定する。
            *useShadowMap = std::any_of(lights, lights + count, [](const FogLight& light) {
                return light.IesProfile.z > 0.0f;
            });
        }
        return count;
    }

    static void UploadConstants(UINT slot, UINT lightCount, bool fog, bool gasOnly, bool exposure, bool motionBlur,
                                bool dof, float dofRadius)
    {
        const Settings& settings = s_Settings;
        Constants constants{};
        const EntityID camera = Camera::GetCameraEntity();
        XMFLOAT3 position = {0.0f, 0.0f, 0.0f};
        if (camera != g_kINVALID_ENTITY && ComponentManager::HasComponent<TransformComponent>(camera))
        {
            position = ComponentManager::GetComponentUnchecked<TransformComponent>(camera).Position;
        }
        XMMATRIX view, projection;
        Camera::GetCameraMatrices(camera, view, projection);
        const XMMATRIX viewProjection = view * projection;
        XMStoreFloat4x4(&constants.InvViewProjection, XMMatrixTranspose(XMMatrixInverse(nullptr, viewProjection)));
        const auto& air = Atmosphere::GetParameters();
        const float nearDistance = FroxelNearDistance();
        const float farDistance = FroxelFarDistance();
        if (nearDistance != s_PrevFogNear || farDistance != s_PrevFogFar)
        {
            s_FogHistoryValid = false;
            s_PrevFogNear = nearDistance;
            s_PrevFogFar = farDistance;
        }
        const float mieG = std::clamp(air.MieG, -0.95f, 0.95f);
        const float shaftG = fog && !gasOnly && settings.FogAnisotropicShafts ? mieG : 0.0f;
        if (shaftG != s_PrevShaftG)
        {
            s_FogHistoryValid = false; // 前の位相関数の光芒が残らないようにする。
            s_PrevShaftG = shaftG;
        }
        const HeightFogShader::Constants heightFog = HeightFogShader::Build(air, GetHeightFogCoverage());
        const bool proceduralFog = fog && !gasOnly && air.Enabled && air.HeightFogEnabled &&
                                   air.HeightFogWeatherDriven && RenderQuality::HasProceduralWeather();
        const float weatherExtinction = proceduralFog ? heightFog.Params[0].y : 0.0f;
        const auto weatherFogScene = TemporalHistory::Context::Capture(0, 0, 0, 0).SceneGeneration;
        if ((proceduralFog && weatherFogScene != s_PrevWeatherFogScene) ||
            !RenderQuality::WeatherFogHistoryCompatible(s_PrevProceduralFog, s_PrevWeatherFogExtinction,
                                                        proceduralFog, weatherExtinction))
        {
            s_FogHistoryValid = false;
        }
        s_PrevWeatherFogScene = weatherFogScene;
        s_PrevProceduralFog = proceduralFog;
        s_PrevWeatherFogExtinction = weatherExtinction;
        constants.PrevViewProjection = s_FogHistoryValid ? s_PrevViewProjection : XMFLOAT4X4{};
        const float deltaTime = std::clamp(World::GetRawDeltaTime(), 0.0f, 0.25f);
        constants.CameraPosition = {position.x, position.y, position.z, deltaTime};
        constants.PrevCameraPosition = {s_PrevCamera.x, s_PrevCamera.y, s_PrevCamera.z,
                                        s_FogHistoryValid ? 1.0f : 0.0f};
        XMStoreFloat4x4(&s_PrevViewProjection, XMMatrixTranspose(viewProjection));
        s_PrevCamera = position;

        const auto& fogVolumes = LocalHeightFog::GetVolumes();
        const UINT fogCount =
            gasOnly ? 0u : static_cast<UINT>((std::min)(fogVolumes.size(), static_cast<size_t>(kMaxLocalFog)));
        constants.Extent = {s_Width, s_Height, s_Frame, lightCount};
        constants.FroxelExtent = {s_FroxelExtent.x, s_FroxelExtent.y, s_FroxelExtent.z, fogCount};
        constants.FogDepth = {nearDistance, farDistance, log2f(farDistance / nearDistance),
                              std::clamp(settings.FogHistoryWeight, 0.0f, 0.97f)};
        if (fog)
        {
            const float slicesPerOctave = static_cast<float>(s_FroxelExtent.z) / constants.FogDepth.z;
            const float ratio = exp2f(1.0f / slicesPerOctave);
            const float center0 = 0.5f * nearDistance * ratio;
            const float center1 = center0 * (1.0f + ratio);
            constants.FroxelHistoryGrid = {center0, center1, 1.0f / (center1 - center0), slicesPerOctave};
        }
        const float density = air.Enabled && !gasOnly ? (std::max)(0.0f, air.Density) : 0.0f;
        constants.FogMedium0 = {density, (std::max)(0.0f, air.HeightFalloff), (std::max)(0.0f, air.Extinction),
                                (std::max)(0.0001f, air.DistanceScale)};
        constants.FogMedium1 = {(std::max)(0.0f, air.RayleighStrength), (std::max)(0.0f, air.MieStrength),
                                mieG,
                                (std::max)(0.0f, air.LightShaftStrength) * (std::max)(0.0f, settings.FogScattering)};
        constants.FogRayleighColor = {air.RayleighColor.x, air.RayleighColor.y, air.RayleighColor.z,
                                      (std::max)(0.0f, air.AmbientStrength) * (std::max)(0.0f, settings.FogAmbient)};
        constants.FogMieColor = {air.MieColor.x, air.MieColor.y, air.MieColor.z,
                                 Raytracing::GetSceneAddress() ? 1.0f : 0.0f};
        const float daylight = DayNightCycle::GetDaylight();
        constants.FogAmbientColor = {0.35f * daylight + 0.01f, 0.45f * daylight + 0.012f, 0.6f * daylight + 0.02f,
                                     0.0f};
        for (UINT index = 0; index < fogCount; ++index)
        {
            const auto& volume = fogVolumes[index];
            constants.LocalFogData0[index] = {volume.Position.x, volume.Position.y, volume.Position.z,
                                              (std::max)(volume.Radius, 0.01f)};
            constants.LocalFogData1[index] = {(std::max)(volume.HeightFalloff, 0.0f), (std::max)(volume.Density, 0.0f),
                                              static_cast<float>(volume.Shape), static_cast<float>(volume.Enabled)};
            constants.LocalFogColor[index] = {volume.Color.x, volume.Color.y, volume.Color.z, 0.0f};
        }
        constants.MegaLightsFog = {s_MegaLightsFog ? 1u : 0u, static_cast<UINT>(MegaLights::GetFogSamples()), 0u, 0u};
        std::copy(std::begin(heightFog.Params), std::end(heightFog.Params), std::begin(constants.HeightFogParams));
        if (gasOnly)
        {
            constants.HeightFogParams[0].x = 0.0f; // 気体場だけを描くときは高さフォグも加えない
        }
        const XMFLOAT3 skySun = AtmosphereLut::ResolveSkySunDirection();
        constants.HeightFogSky = {skySun.x, skySun.y, skySun.z, DayNightCycle::GetSettings().SkyIntensity};
        const bool gasVolume = fog && GasVolumeTexture::Resource();
        if (gasVolume)
        {
            XMFLOAT3 corners[BoundingBox::CORNER_COUNT];
            GasVolumeTexture::Bounds().GetCorners(corners);
            XMFLOAT3 minimum = corners[0], maximum = corners[0];
            for (const auto& corner : corners)
            {
                minimum = {(std::min)(minimum.x, corner.x), (std::min)(minimum.y, corner.y),
                           (std::min)(minimum.z, corner.z)};
                maximum = {(std::max)(maximum.x, corner.x), (std::max)(maximum.y, corner.y),
                           (std::max)(maximum.z, corner.z)};
            }
            // 雲の水滴（有効半径 約 10 µm）の可視域の非対称因子（Hansen & Travis 1974）。
            constexpr float kCondensateAsymmetry = 0.85f;
            constants.GasVolumeMin = {minimum.x, minimum.y, minimum.z, 1.0f};
            constants.GasVolumeMax = {maximum.x, maximum.y, maximum.z, kCondensateAsymmetry};
        }
        const float minLog = -10.0f, maxLog = 6.0f;
        constants.ExposureParams = {minLog, maxLog - minLog, settings.ExposureCompensation,
                                    (std::max)(0.01f, settings.ExposureSpeed)};
        const float lowPercent = std::clamp(settings.ExposureLowPercent, 0.0f, 0.99f);
        constants.ExposureLimits = {exp2f(settings.ExposureMinEv),
                                    exp2f((std::max)(settings.ExposureMinEv, settings.ExposureMaxEv)), lowPercent,
                                    std::clamp(settings.ExposureHighPercent, lowPercent + 0.01f, 1.0f)};
        // Match HistogramBuild's half-rate dispatch, including partial tiles.
        // Oversized/empty grids safely fall back to the unchanged global exposure.
        const UINT tilesX = HistogramGroups(s_Width);
        const UINT tilesY = HistogramGroups(s_Height);
        if (exposure && settings.LocalExposure && tilesX && tilesY && tilesX * tilesY <= kExposureFloats - 4)
        {
            constants.LocalExposureParams = {static_cast<float>(tilesX), static_cast<float>(tilesY),
                                             std::clamp(settings.LocalExposureStrength, 0.0f, 1.0f), 0.0f};
        }
        constants.MotionBlurParams = {
            std::clamp(settings.MotionBlurShutter, 0.0f, 2.0f), std::clamp(settings.MotionBlurMaxPixels, 1.0f, 128.0f),
            static_cast<float>(std::clamp(settings.MotionBlurSamples, 2, 32)), motionBlur ? 1.0f : 0.0f};
        constants.DofParams = {(std::max)(0.05f, settings.FocusDistance), (std::max)(0.0f, settings.FocusRange),
                               dofRadius, std::clamp(settings.NearBlurStrength, 0.0f, 1.0f)};
        // ビット1：物理スカイは自身の大気をすでに積分しているため、従来の大気パスと同様に、
        // 背景には追加のフォグを適用しない。
        // ビット8：気体場だけを描く（大気・ローカルフォグ・ライトの光芒を加えない）。
        // 気体場があるときは、空を背景にした雲も見えるように、物理スカイの空のピクセルにもフォグを合成する。
        UINT fogFlags = 0;
        if (fog)
        {
            fogFlags |= 1u;
            if (shaftG != 0.0f)
            {
                fogFlags |= 16u; // 光芒の等方位相を Mie の位相で置き換える。
            }
            if (gasOnly)
            {
                fogFlags |= 8u;
            }
            if (air.Enabled && air.PhysicalSky && !gasVolume)
            {
                fogFlags |= 2u;
            }
            if (CloudRenderer::IsActive())
            {
                fogFlags |= 4u;
            }
        }
        constants.Features = {fogFlags, exposure ? 1u : 0u, motionBlur ? 1u : 0u, dof ? 1u : 0u};
        // w = 1 の場合、ExposureAdapt は保存状態を無視する（未初期化バッファ、再有効化）。
        constants.FogAmbientColor.w = exposure && s_ExposureReset ? 1.0f : 0.0f;
        if (s_MappedConstants)
        {
            memcpy(s_MappedConstants + slot * kConstantStride, &constants, sizeof(constants));
            memset(s_MappedConstants + slot * kConstantStride + kDisabledCloudOffset, 0,
                   CloudRenderer::kParameterStride);
        }
    }
};



