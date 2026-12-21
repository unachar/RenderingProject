#include "pch.h"
#include "cloudrenderer.h"
#include "cloudpanoramahistory.h"
#include "cloudwind.h"
#include "cloudweather.h"
#include "renderquality.h"
#include "rendererstate.h"
#include "renderprofiler.h"
#include "graphicslog.h"
#include "proceduralio.h"
#include "proceduralstudio.h"
#include "materialasset.h"
#include "materialgraphbake.h"
#include "materialmanager.h"
#include "science/core/scienceengine.h"
#include <algorithm>
#include <cwctype>
#include <future>
#include <DirectXPackedVector.h>
#include <cstddef>
#include "persistentpsocache.h"
#include "camera.h"
#include "atmospherelut.h"
#include "lightingresources.h"
#include "raytracing.h"

namespace
{
    constexpr UINT kFrames = RendererState::g_kFRAME_COUNT;
    static_assert(kFrames * 3 == CloudRenderer::kRtvCount);
    constexpr UINT kDescriptorStart = RendererState::g_kCLOUD_DESCRIPTOR_START;
    constexpr UINT kBaseSrv = kDescriptorStart;
    constexpr UINT kBaseUav = kDescriptorStart + 1;
    constexpr UINT kDetailSrv = kDescriptorStart + 2;
    constexpr UINT kDetailUav = kDescriptorStart + 3;
    constexpr UINT kFrameSrv = kDescriptorStart + 4;
    // 時間方向に蓄積した雲（フレームごと）。レイマーチの 2 枚の後ろに並べる。
    constexpr UINT kHistorySrv = kFrameSrv + kFrames * 2;
    // One stable procedural SRV, plus independently retired simulation versions.
    constexpr UINT kSimulationSrv = kHistorySrv + kFrames;
    static_assert(kSimulationSrv + kFrames <= RendererState::g_kATMOSPHERE_LUT_DESCRIPTOR_START);
    // 前フレームの蓄積結果を混ぜる割合。大きいほど滑らかだが、急な変化への追従が遅れる（近傍クリップで残像を抑える）。
    constexpr float kHistoryBlend = 0.9f;
    constexpr D3D12_RESOURCE_STATES kRead = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr D3D12_RESOURCE_STATES kNoiseRead =
        D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    // 反射用の雲パノラマ（八面体マップ）の 1 辺。CloudPanorama.hlsli の kCloudPanoramaSize と一致させる。
    // 256 で上半球の 1 テクセルが約 0.7 度。反射は粗さ・NRD・時間ブレンドが入るため十分な解像度を保ちつつ負荷を抑える。
    constexpr UINT kPanoramaSize = 256;
    // パノラマの前フレームの値に新しい結果を混ぜる割合。ステップ開始位置のずらしをフレームごとに変えて
    // ノイズを均す。0.5 なら古い値は数フレームで消えるので、速く動く雲でも尾を引かない。
    constexpr float kPanoramaBlend = 0.5f;
    // パノラマは毎フレーム均一に更新し、隔フレーム更新による GPU フレーム時間の鋸歯状変動を無くす。
    constexpr UINT kPanoramaUpdateInterval = 1;
    constexpr DXGI_FORMAT kPanoramaFormat = DXGI_FORMAT_R16G16B16A16_FLOAT;

    struct LayerConstants
    {
        XMFLOAT4 Layer;
        XMFLOAT4 Shape;
        XMFLOAT4 Wind;
    };

    static_assert(sizeof(LayerConstants) == 48);

    struct alignas(16) Constants
    {
        XMFLOAT4 Layer;
        XMFLOAT4 Shape;
        XMFLOAT4 Lighting;
        XMFLOAT4 Wind;
        XMUINT4 Quality;
        XMFLOAT4 Extent;
        XMFLOAT4 Trace;
        LayerConstants AdditionalLayers[CloudSettings::MaxLayers - 1];
        // Simulation.w が 1/2：Mie 散乱の係数 g_HG, g_D, α, w_D。0：地表 Y、m / ワールド単位、0、0。
        XMFLOAT4 Optics;
        // 雲解像モデルの場：領域原点 X, Z（ワールド）、1 / 領域幅（ワールド）、モード（0 無効、1 敷き詰め、2 単一領域）
        XMFLOAT4 Simulation;
        // 領域の下端 Y（ワールド）、1 / 領域の高さ（ワールド）、輪郭のぼけ幅、空の光の遮りの強さ
        XMFLOAT4 SimulationVertical;
        // 敷き詰めのずらし振幅（領域幅に対する割合）、1 / ずらしの周期（領域幅単位）、補間（0 線形、1 3 次）、
        // 細部を効かせる輪郭の消散係数 [1/m]
        XMFLOAT4 SimulationSampling;
        // 風に伴う雲の形状変化：x = ベース対流位相、yz = 正規化風向き（高度シアー用）、w = 細部対流位相
        XMFLOAT4 Evolution;
        // 前フレームのビュー射影（転置済み）。時間方向の蓄積で履歴を再投影する。
        XMFLOAT4X4 PreviousViewProjection;
        // x = フレーム番号、y = 履歴の混合率（0 で履歴なし）、z = 時間方向のジッター有効、w = 雲間の光芒のコントラスト
        XMFLOAT4 Temporal;
    };

    static_assert(sizeof(Constants) == 416 && offsetof(Constants, Quality) == 64 && offsetof(Constants, Trace) == 96);
    static_assert(offsetof(Constants, AdditionalLayers) == 112 && offsetof(Constants, Optics) == 256);
    static_assert(offsetof(Constants, Evolution) == 320 && offsetof(Constants, PreviousViewProjection) == 336);
    static_assert(offsetof(Constants, Temporal) == 400);
    // b9 の既存フィールドのオフセットを維持し、同じ 512 バイトの枠に光輸送の設定を追加。
    struct alignas(16) SunConstants
    {
        XMFLOAT4 Grid;     // 雲底に投影した格子中心 XZ、雲底 Y、雲頂 Y
        XMFLOAT4 Light;    // 太陽方向 XZ / Y、格子幅、太陽光の光学的厚さの倍率
        XMFLOAT4 Sampling; // 有効な幅と高さ、奥行きの分割数、光芒のステップ数、多重散乱の比
    };
    struct alignas(16) CloudBuffer
    {
        Constants Medium;
        SunConstants Sun;
        XMFLOAT4 Gaussian; // b9: mode, time [0,128), patch width in world units, exactly representable seed
    };
    static_assert(offsetof(CloudBuffer, Sun) == 416 && offsetof(CloudBuffer, Gaussian) == 464);
    static_assert(sizeof(CloudBuffer) == 480);
    constexpr UINT kConstantStride = (sizeof(CloudBuffer) + 255) & ~255u;
    static_assert(kConstantStride == CloudRenderer::kParameterStride);

    struct FrameResources
    {
        ComPtr<ID3D12Resource> Color;
        ComPtr<ID3D12Resource> Depth;
        ComPtr<ID3D12Resource> History; // 時間方向に蓄積した散乱・透過率（合成とレンズフレアが読む）
        UINT Width = 0;
        UINT Height = 0;
    };

    // 凝結モードのレイヤー：ワールド共通の大気から地表の空気塊を持ち上げ、雲底と雲頂を決める。
    //  雲底 = 持ち上げ凝結高度（LCL）
    //  雲頂 = 強制上昇の高さ。その途中で自由対流高度（LFC）に達すれば、浮力で平衡高度（EL）まで昇る
    struct CondensationLayer
    {
        Science::ParcelAnalysis Parcel;
        double TopMeters = 0.0;
        bool FreeConvection = false;
        float BottomHeight = 0.0f;
        float TopHeight = 0.0f;

        bool FormsCloud() const
        {
            return Parcel.LiftingCondensationLevel.has_value() && TopHeight > BottomHeight;
        }
    };

    CondensationLayer ResolveCondensation(const CloudLayerSettings::CondensationSettings& settings)
    {
        const auto& atmosphere = Science::ScienceEngine::Atmosphere();
        CondensationLayer result;
        result.Parcel = Science::ScienceEngine::SurfaceParcel();
        if (!result.Parcel.LiftingCondensationLevel)
        {
            return result;
        }
        result.TopMeters = settings.AvailableLiftMeters;
        const auto& freeConvection = result.Parcel.LevelOfFreeConvection;
        if (freeConvection && *freeConvection <= settings.AvailableLiftMeters && result.Parcel.EquilibriumLevel)
        {
            result.FreeConvection = true;
            result.TopMeters = std::max(result.TopMeters, *result.Parcel.EquilibriumLevel);
        }
        const double metersPerUnit = atmosphere.MetersPerWorldUnit;
        result.BottomHeight =
            static_cast<float>(atmosphere.GroundWorldHeight + *result.Parcel.LiftingCondensationLevel / metersPerUnit);
        result.TopHeight = static_cast<float>(atmosphere.GroundWorldHeight + result.TopMeters / metersPerUnit);
        return result;
    }

    XMFLOAT4 ResolveLayerForRendering(const CloudLayerSettings& layer)
    {
        float coverage = 0.0f;
        if (layer.LayerEnabled)
        {
            coverage = layer.Coverage;
        }
        if (layer.Condensation.Enabled && coverage > 0.0f)
        {
            const auto result = ResolveCondensation(layer.Condensation);
            if (result.FormsCloud())
            {
                return {result.BottomHeight, result.TopHeight, coverage, layer.Density};
            }
            coverage = 0.0f;
        }
        return {layer.BottomHeight, layer.TopHeight, coverage, layer.Density};
    }

    CloudSettings g_Settings;
    bool g_GaussianActive = false;
    double g_GaussianSeconds = 0.0;
    uint32_t g_GaussianSeed = 0;

    XMFLOAT4 MakeGaussianConstants(double& seconds, float deltaTime, uint32_t seed)
    {
        constexpr double period = 128.0;
        if (std::isfinite(deltaTime) && deltaTime > 0.0f)
        {
            // First reduce dt so even a very long pause cannot discard the existing subsecond phase.
            seconds = std::fmod(seconds + std::fmod(static_cast<double>(deltaTime), period), period);
        }
        const float t = static_cast<float>(seconds);
        const uint32_t packedSeed = (seed ^ ((seed >> 16) * 0x9e3779b9u)) & 0xffffu;
        return {1.0f, t < 128.0f ? t : 0.0f, 1600.0f, static_cast<float>(packedSeed)};
    }

    bool UsesSimulatedClouds()
    {
        if (Science::ScienceEngine::HasSceneSettings())
        {
            return Science::ScienceEngine::CloudModel().Enabled;
        }
        return g_Settings.ShapeSource == CloudShapeSource::Simulation;
    }

    bool CloudsEnabled()
    {
        if (Science::ScienceEngine::HasSceneSettings() && Science::ScienceEngine::CloudModel().Enabled)
        {
            return true;
        }
        return g_Settings.Enabled && (!Science::ScienceEngine::HasSceneSettings() ||
                                      g_Settings.ShapeSource != CloudShapeSource::Simulation);
    }
    ComPtr<ID3D12Device> g_Device;
    ComPtr<ID3D12DescriptorHeap> g_Heap;
    ComPtr<ID3D12RootSignature> g_DrawRoot;
    ComPtr<ID3D12RootSignature> g_NoiseRoot;
    ComPtr<ID3D12RootSignature> g_SunRoot;
    ComPtr<ID3D12PipelineState> g_SunPso;
    ComPtr<ID3D12Resource> g_SunVolume;
    // 太陽光の格子は、配置（格子の位置・向き・雲の形の設定）が変わらない間は数フレームに分けて作り直す。
    // 風で雲が数フレームに動く距離は格子の 1 テクセルよりずっと小さいので、8 フレーム分割で十分滑らかに追従する。
    constexpr UINT kSunVolumeUpdateFrames = 12;
    // 配置・密度ソースの変更は全行に反映する。アップロード待ちのデータは含めない。
    struct SunVolumeLayout
    {
        uint64_t VolumeRevision;
        XMFLOAT4 Layer;
        XMFLOAT4 Shape;
        XMFLOAT4 AdditionalLayers[CloudSettings::MaxLayers - 1][2]; // Layer と Shape
        XMFLOAT4 Simulation;
        XMFLOAT4 SimulationVertical;
        XMFLOAT4 SimulationSampling;
        XMFLOAT4 Grid;
        XMFLOAT4 Light;
        XMFLOAT4 Sampling;
        UINT LayerCount;
        uint32_t Seed;
    };
    // 連続する変化だけを分散更新する。静止後も最後の 1 行群だけでなく全行群が追いつくまで続ける。
    struct SunVolumeMotion
    {
        uint64_t SimulationVersion;
        XMFLOAT4 Wind[CloudSettings::MaxLayers];
        XMFLOAT4 Evolution;
    };
    SunVolumeLayout g_SunVolumeLayout{};
    std::array<SunVolumeMotion, kSunVolumeUpdateFrames> g_SunVolumeMotions{};
    bool g_SunVolumeComplete = false; // 今の配置で格子の全行が書かれているか
    UINT g_SunVolumeUpdatePhase = 0;
    ComPtr<ID3D12PipelineState> g_RaymarchPso;
    ComPtr<ID3D12PipelineState> g_ResolvePso;
    ComPtr<ID3D12PipelineState> g_CompositeHdrPso;
    ComPtr<ID3D12PipelineState> g_CompositeLdrPso;
    ComPtr<ID3D12PipelineState> g_PanoramaPso;
    ComPtr<ID3D12PipelineState> g_BasePso;
    ComPtr<ID3D12PipelineState> g_DetailPso;
    ComPtr<ID3D12Resource> g_BaseNoise;
    ComPtr<ID3D12Resource> g_DetailNoise;
    ComPtr<ID3D12Resource> g_Constants;
    array<FrameResources, kFrames> g_Frames;
    // このフレームの Render で雲を描いたか（レンズフレアの遮蔽判定用）。Render の冒頭で毎フレーム下ろす。
    bool g_RenderedValid = false;
    UINT g_RenderedIndex = 0;
    // 反射用の雲パノラマ。Render が書き、次フレームの RayReflections が読む（同じキューで順に実行される）。
    // 描画の間以外は kNoiseRead（ピクセル・非ピクセルの両シェーダーから読める状態）に置く。
    ComPtr<ID3D12Resource> g_Panorama;
    // 反射のパノラマ参照の視差補正に使う雲の代表高度（最も低い有効な層。直近の定数から求める）
    float g_ReflectionCloudHeight = 0.0f;
    bool g_ReflectionCloudHeightValid = false;
    ComPtr<ID3D12DescriptorHeap> g_PanoramaRtvHeap;
    bool g_PanoramaNeedsClear = false;
    // 直近の Render でパノラマを更新したか。雲を描かなかったフレームの後は反射に古い雲を出さない。
    bool g_PanoramaValid = false;
    UINT g_PanoramaFramesSinceUpdate = 0;
    CloudPanoramaHistory::SolarSample g_PanoramaObservedSun;

    CloudPanoramaHistory::SolarSample ObservePanoramaSun()
    {
        CloudPanoramaHistory::SolarSample sample;
        const auto direction = AtmosphereLut::ResolveSkySunDirection();
        sample.Direction = {direction.x, direction.y, direction.z};
        sample.Valid = std::isfinite(direction.x) && std::isfinite(direction.y) && std::isfinite(direction.z);
        const auto entity = LightingResources::GetCurrentSkySunEntity();
        if (entity != g_kINVALID_ENTITY)
        {
            sample.Source = entity;
            const auto& light = ComponentManager::GetComponentUnchecked<LightComponent>(entity);
            const auto& sun = ComponentManager::GetComponentUnchecked<SunComponent>(entity);
            const auto& cycle = DayNightCycle::GetSettings();
            sample.Automatic = cycle.AutomaticLighting && sun.SyncDirectionalLight;
            if (sample.Automatic)
            {
                // Ground RGB has an animated horizon fade; compare the actual cloud source instead.
                sample.Irradiance.fill((std::max)(cycle.DayIntensity, 0.0f));
            }
            else
            {
                const float intensity = (std::max)(light.Intensity, 0.0f);
                sample.Irradiance = {(std::max)(light.Color.x, 0.0f) * intensity,
                                     (std::max)(light.Color.y, 0.0f) * intensity,
                                     (std::max)(light.Color.z, 0.0f) * intensity};
            }
            for (float radiance : sample.Irradiance)
                sample.Valid = sample.Valid && std::isfinite(radiance);
        }
        return sample;
    }
    // 時間方向の蓄積の状態。Render が History を書き終えたら g_HistoryReady を立て、次の PrepareLighting が使う。
    bool g_HistoryReady = false;
    struct CloudHistoryIdentity
    {
        uint64_t VolumeRevision = 0;
        uint32_t Seed = 0;
        bool Simulation = false;
        bool Normal = false;
        bool operator==(const CloudHistoryIdentity&) const = default;
    };
    CloudHistoryIdentity g_PreparedCloudHistory;
    CloudHistoryIdentity g_LastCloudHistory;
    uint64_t g_CustomNoiseRequest = 0;
    uint64_t g_AppliedCustomNoise = 0;
    uint64_t g_SimulationHistoryRevision = 0;
    UINT g_HistoryIndex = 0;
    bool g_UseHistory = false; // このフレームで前フレームの History を混ぜるか
    UINT g_TemporalFrame = 0;
    XMFLOAT4X4 g_PreviousViewProjection{};
    UINT8* g_Mapped = nullptr;
    UINT g_Increment = 0;
    UINT g_RtvIncrement = 0;
    D3D12_CPU_DESCRIPTOR_HANDLE g_RtvStart{};
    bool g_NoiseDirty = true;
    bool g_Available = false;
    uint32_t g_GeneratedSeed = 0;
    UINT g_GenerationCount = 0;
    // 長時間動作してもフレーム単位の増分が失われないよう、オフセットを倍精度で保持する。
    CloudWind::Motion g_Wind;
    CloudWeather::Drive g_LastWeather;
    constexpr UINT kBaseExtent = 128;
    // ユーザー指定のベースノイズ（Procedural Studio / テクスチャ駆動）。CPU 側に保持し、
    // デバイスリセットや雲の有効化による組み込みノイズ再生成の後に、再アップロードできるようにする。
    vector<float> g_CustomNoise;
    string g_CustomLabel;
    bool g_CustomActive = false;
    bool g_CustomPending = false;
    array<ComPtr<ID3D12Resource>, kFrames> g_CustomUploads;
    // 雲解像モデルの消散係数 σ_ext [1/m]。使用済みスロットは送信フェンスまで保持する。
    struct SimulationSrvSlot
    {
        ComPtr<ID3D12Resource> Volume;
        UINT64 Fence = 0;
    };
    std::array<SimulationSrvSlot, kFrames> g_SimulationSrvs{};
    UINT g_SimulationSrvSlot = kFrames;
    struct SimulationUpload
    {
        ComPtr<ID3D12Resource> Buffer;
        std::shared_ptr<const Science::CloudFieldSnapshot> Snapshot;
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT Layout{};
        BYTE* Mapped = nullptr;
        UINT64 Capacity = 0;
        UINT64 Fence = 0;
        size_t RowsCopied = 0;
    } g_SimulationUpload;
    std::shared_ptr<const Science::CloudFieldSnapshot> g_SimulationSnapshot; // 最後にアップロードした場
    bool g_SimulationBound = false;

    D3D12_CPU_DESCRIPTOR_HANDLE Cpu(UINT index)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_Heap->GetCPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    D3D12_GPU_DESCRIPTOR_HANDLE Gpu(UINT index)
    {
        return CD3DX12_GPU_DESCRIPTOR_HANDLE(g_Heap->GetGPUDescriptorHandleForHeapStart(), index, g_Increment);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE Rtv(UINT frame, UINT target)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_RtvStart, frame * 2 + target, g_RtvIncrement);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE HistoryRtv(UINT frame)
    {
        return CD3DX12_CPU_DESCRIPTOR_HANDLE(g_RtvStart, kFrames * 2 + frame, g_RtvIncrement);
    }

    enum class CloudPass
    {
        Raymarch,  // 散乱・透過率と距離の 2 枚へ書く
        Resolve,   // 時間方向の蓄積：1 枚へ上書き
        Composite, // シーンへ透過率でブレンド
        Panorama,  // 反射用の雲パノラマ：1 枚へ上書き（更新しないテクセルは discard）
    };

    void Transition(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource, D3D12_RESOURCE_STATES before,
                    D3D12_RESOURCE_STATES after)
    {
        const auto barrier = CD3DX12_RESOURCE_BARRIER::Transition(resource, before, after);
        commands->ResourceBarrier(1, &barrier);
    }

    bool CreateRoot(const CD3DX12_ROOT_SIGNATURE_DESC& desc, ComPtr<ID3D12RootSignature>& root)
    {
        ComPtr<ID3DBlob> blob, errors;
        if (FAILED(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errors)))
        {
            if (errors)
            {
                WriteGraphicsLog("Cloud root signature: %s\n", static_cast<const char*>(errors->GetBufferPointer()));
            }
            return false;
        }
        return SUCCEEDED(
            PersistentPsoCache::CreateRootSignature(g_Device, 0, blob->GetBufferPointer(), blob->GetBufferSize(), IID_PPV_ARGS(&root)));
    }

    bool LoadCompute(const wchar_t* path, ComPtr<ID3D12PipelineState>& pso, ID3D12RootSignature* root)
    {
        ComPtr<ID3DBlob> shader;
        if (FAILED(D3DReadFileToBlob(path, &shader)))
        {
            return false;
        }
        D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = root;
        desc.CS = CD3DX12_SHADER_BYTECODE(shader.Get());
        return SUCCEEDED(PersistentPsoCache::Compute(g_Device.Get(), desc, pso));
    }

    bool LoadGraphics(const wchar_t* path, DXGI_FORMAT format, CloudPass pass, ComPtr<ID3D12PipelineState>& pso)
    {
        ComPtr<ID3DBlob> vertex, pixel;
        if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/postProcessVS.cso", &vertex)) ||
            FAILED(D3DReadFileToBlob(path, &pixel)))
        {
            return false;
        }
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        desc.pRootSignature = g_DrawRoot.Get();
        desc.VS = CD3DX12_SHADER_BYTECODE(vertex.Get());
        desc.PS = CD3DX12_SHADER_BYTECODE(pixel.Get());
        desc.RasterizerState = CD3DX12_RASTERIZER_DESC(D3D12_DEFAULT);
        desc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
        desc.BlendState = CD3DX12_BLEND_DESC(D3D12_DEFAULT);
        desc.DepthStencilState = CD3DX12_DEPTH_STENCIL_DESC(D3D12_DEFAULT);
        desc.DepthStencilState.DepthEnable = FALSE;
        desc.DepthStencilState.StencilEnable = FALSE;
        desc.SampleMask = UINT_MAX;
        desc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        const bool composite = pass == CloudPass::Composite;
        if (pass == CloudPass::Panorama)
        {
            // 結果 = 新しい値 × 係数 + 前の値 × (1 - 係数)。係数は描画時の OMSetBlendFactor で渡す
            auto& blend = desc.BlendState.RenderTarget[0];
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_BLEND_FACTOR;
            blend.DestBlend = D3D12_BLEND_INV_BLEND_FACTOR;
            blend.SrcBlendAlpha = D3D12_BLEND_BLEND_FACTOR;
            blend.DestBlendAlpha = D3D12_BLEND_INV_BLEND_FACTOR;
        }
        desc.NumRenderTargets = pass == CloudPass::Raymarch ? 2 : 1;
        desc.RTVFormats[0] = format;
        if (pass == CloudPass::Raymarch)
        {
            desc.RTVFormats[1] = DXGI_FORMAT_R32G32_FLOAT;
        }
        desc.SampleDesc.Count = 1;
        if (composite)
        {
            auto& blend = desc.BlendState.RenderTarget[0];
            blend.BlendEnable = TRUE;
            blend.SrcBlend = D3D12_BLEND_ONE;
            blend.DestBlend = D3D12_BLEND_SRC_ALPHA;
            blend.SrcBlendAlpha = D3D12_BLEND_ZERO;
            blend.DestBlendAlpha = D3D12_BLEND_ONE;
        }
        return SUCCEEDED(PersistentPsoCache::Graphics(g_Device.Get(), desc, pso));
    }

    bool CreateSunVolume()
    {
        CD3DX12_DESCRIPTOR_RANGE ranges[3];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 31);
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 32);
        ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
        CD3DX12_ROOT_PARAMETER parameters[5];
        for (UINT i = 0; i < 3; ++i)
        {
            parameters[i].InitAsDescriptorTable(1, &ranges[i]);
        }
        parameters[3].InitAsConstantBufferView(9);
        // b10：今回書く行の間隔と開始位置（CloudSunVolumeCS の CloudSunUpdate）
        parameters[4].InitAsConstants(2, 10);
        const CD3DX12_STATIC_SAMPLER_DESC wrap(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                               D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP);
        const CD3DX12_ROOT_SIGNATURE_DESC root(5, parameters, 1, &wrap);
        if (!CreateRoot(root, g_SunRoot) ||
            !LoadCompute(L"shader/hlsl/build/CloudSunVolumeCS.cso", g_SunPso, g_SunRoot.Get()))
        {
            return false;
        }
        // 解像度変更時も in-flight の記述子を上書きしない。格子の有効範囲だけを描く。
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16_FLOAT, CloudSettings::MaxShadowResolution,
            CloudSettings::MaxShadowResolution, CloudSettings::MaxShadowSlices + 1, 1,
            D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
            D3D12FixBufferState(&heap, &desc, kNoiseRead), nullptr, IID_PPV_ARGS(&g_SunVolume))))
        {
            return false;
        }
        g_SunVolume->SetName(L"Cloud Sun Optical Depth");
        g_Device->CreateShaderResourceView(g_SunVolume.Get(), nullptr, Cpu(RendererState::g_kCLOUD_SUN_SRV));
        g_Device->CreateUnorderedAccessView(g_SunVolume.Get(), nullptr, nullptr, Cpu(RendererState::g_kCLOUD_SUN_UAV));
        return true;
    }

    bool CreateNoise(UINT extent, UINT srvIndex, UINT uavIndex, ComPtr<ID3D12Resource>& resource)
    {
        // 小さいノイズ形式を優先し、型付き R8 UAV 書き込み非対応時はフォールバックする。
        DXGI_FORMAT format = DXGI_FORMAT_R16_FLOAT;
        D3D12_FEATURE_DATA_FORMAT_SUPPORT support{DXGI_FORMAT_R8_UNORM};
        if (SUCCEEDED(g_Device->CheckFeatureSupport(D3D12_FEATURE_FORMAT_SUPPORT, &support, sizeof(support))) &&
            (support.Support1 & D3D12_FORMAT_SUPPORT1_SHADER_SAMPLE) &&
            (support.Support2 & D3D12_FORMAT_SUPPORT2_UAV_TYPED_STORE))
        {
            format = DXGI_FORMAT_R8_UNORM;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(format, extent, extent, static_cast<UINT16>(extent), 1,
                                                       D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, kNoiseRead), nullptr,
                                                     IID_PPV_ARGS(&resource))))
        {
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = desc.Format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture3D.MipLevels = 1;
        g_Device->CreateShaderResourceView(resource.Get(), &srv, Cpu(srvIndex));
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = desc.Format;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE3D;
        uav.Texture3D.WSize = extent;
        g_Device->CreateUnorderedAccessView(resource.Get(), nullptr, &uav, Cpu(uavIndex));
        WriteGraphicsLog("Cloud noise: %ux%ux%u format=%s\n", extent, extent, extent,
                         format == DXGI_FORMAT_R8_UNORM ? "R8_UNORM" : "R16_FLOAT");
        return true;
    }

    bool CreateTarget(UINT width, UINT height, DXGI_FORMAT format, UINT srvIndex, D3D12_CPU_DESCRIPTOR_HANDLE rtv,
                      ComPtr<ID3D12Resource>& resource)
    {
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc =
            CD3DX12_RESOURCE_DESC::Tex2D(format, width, height, 1, 1, 1, 0, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, D3D12FixBufferState(&heap, &desc, kRead), nullptr,
                                                     IID_PPV_ARGS(&resource))))
        {
            return false;
        }
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = format;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        g_Device->CreateShaderResourceView(resource.Get(), &srv, Cpu(srvIndex));
        g_Device->CreateRenderTargetView(resource.Get(), nullptr, rtv);
        return true;
    }

    // 反射用の雲パノラマを作る。作り直した直後は中身が未定義なので、最初の描画の前に 0（雲なし）で消す。
    bool EnsurePanorama()
    {
        if (g_Panorama && g_PanoramaRtvHeap)
        {
            return true;
        }
        g_Panorama.Reset();
        g_PanoramaRtvHeap.Reset();
        D3D12_DESCRIPTOR_HEAP_DESC rtvHeap{};
        rtvHeap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        rtvHeap.NumDescriptors = 1;
        if (FAILED(g_Device->CreateDescriptorHeap(&rtvHeap, IID_PPV_ARGS(&g_PanoramaRtvHeap))))
        {
            return false;
        }
        const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
        const auto desc = CD3DX12_RESOURCE_DESC::Tex2D(kPanoramaFormat, kPanoramaSize, kPanoramaSize, 1, 1, 1, 0,
                                                       D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET);
        const D3D12_CLEAR_VALUE clear{kPanoramaFormat, {0.0f, 0.0f, 0.0f, 0.0f}};
        if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, kNoiseRead, &clear,
                                                     IID_PPV_ARGS(&g_Panorama))))
        {
            g_PanoramaRtvHeap.Reset();
            return false;
        }
        g_Panorama->SetName(L"Cloud Reflection Panorama");
        g_Device->CreateRenderTargetView(g_Panorama.Get(), nullptr,
                                         g_PanoramaRtvHeap->GetCPUDescriptorHandleForHeapStart());
        g_PanoramaNeedsClear = true;
        g_PanoramaValid = false;
        return true;
    }

    bool EnsureFrame(UINT index, UINT width, UINT height)
    {
        auto& frame = g_Frames[index];
        if (frame.Color && frame.Depth && frame.History && frame.Width == width && frame.Height == height)
        {
            return true;
        }
        if (g_HistoryIndex == index)
        {
            g_HistoryReady = false; // 作り直す History は前フレームの履歴として使えない
        }
        // 描画側はコマンドリストの記録前に、このフレームのフェンス完了を待っている。
        frame = {};
        if (!CreateTarget(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, kFrameSrv + index * 2, Rtv(index, 0),
                          frame.Color) ||
            !CreateTarget(width, height, DXGI_FORMAT_R32G32_FLOAT, kFrameSrv + index * 2 + 1, Rtv(index, 1),
                          frame.Depth) ||
            !CreateTarget(width, height, DXGI_FORMAT_R16G16B16A16_FLOAT, kHistorySrv + index, HistoryRtv(index),
                          frame.History))
        {
            frame = {};
            return false;
        }
        frame.Width = width;
        frame.Height = height;
        frame.Color->SetName(L"Cloud Scattering / Transmittance");
        frame.Depth->SetName(L"Cloud Scene / Weighted Depth");
        frame.History->SetName(L"Cloud Temporal History");
        return true;
    }

    void DispatchNoise(ID3D12GraphicsCommandList* commands, ID3D12Resource* resource, ID3D12PipelineState* pso,
                       UINT uavIndex, UINT extent)
    {
        Transition(commands, resource, kNoiseRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commands->SetPipelineState(pso);
        commands->SetComputeRootSignature(g_NoiseRoot.Get());
        commands->SetComputeRootDescriptorTable(0, Gpu(uavIndex));
        const UINT constants[] = {g_Settings.Seed, extent};
        commands->SetComputeRoot32BitConstants(1, 2, constants, 0);
        commands->Dispatch((extent + 3) / 4, (extent + 3) / 4, (extent + 3) / 4);
        Transition(commands, resource, D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kNoiseRead);
    }

    bool UploadCustomNoise(ID3D12GraphicsCommandList* commands, UINT frame)
    {
        if (!g_BaseNoise || g_CustomNoise.size() != size_t(kBaseExtent) * kBaseExtent * kBaseExtent)
        {
            return false;
        }
        const DXGI_FORMAT format = g_BaseNoise->GetDesc().Format;
        const UINT bytesPerTexel = format == DXGI_FORMAT_R8_UNORM ? 1u : 2u;
        vector<uint8_t> texels(g_CustomNoise.size() * bytesPerTexel);
        for (size_t i = 0; i < g_CustomNoise.size(); ++i)
        {
            const float value = clamp(g_CustomNoise[i], 0.0f, 1.0f);
            if (bytesPerTexel == 1)
            {
                texels[i] = static_cast<uint8_t>(value * 255.0f + 0.5f);
            }
            else
            {
                const auto half = PackedVector::XMConvertFloatToHalf(value);
                memcpy(&texels[i * 2], &half, 2);
            }
        }
        auto& upload = g_CustomUploads[frame % kFrames];
        const UINT64 bytes = GetRequiredIntermediateSize(g_BaseNoise.Get(), 0, 1);
        if (!upload || upload->GetDesc().Width < bytes)
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto desc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
            if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(upload.ReleaseAndGetAddressOf()))))
            {
                return false;
            }
            upload->SetName(L"Cloud Custom Noise Upload");
        }
        D3D12_SUBRESOURCE_DATA data{};
        data.pData = texels.data();
        data.RowPitch = LONG_PTR(kBaseExtent) * bytesPerTexel;
        data.SlicePitch = data.RowPitch * kBaseExtent;
        Transition(commands, g_BaseNoise.Get(), kNoiseRead, D3D12_RESOURCE_STATE_COPY_DEST);
        const bool copied = UpdateSubresources(commands, g_BaseNoise.Get(), upload.Get(), 0, 0, 1, &data) != 0;
        Transition(commands, g_BaseNoise.Get(), D3D12_RESOURCE_STATE_COPY_DEST, kNoiseRead);
        return copied;
    }

    ID3D12Resource* SimulationVolume()
    {
        return g_SimulationSrvSlot != kFrames ? g_SimulationSrvs[g_SimulationSrvSlot].Volume.Get() : nullptr;
    }

    void PinSimulationVolume()
    {
        if (g_SimulationSrvSlot != kFrames)
        {
            auto& fence = g_SimulationSrvs[g_SimulationSrvSlot].Fence;
            fence = (std::max)(fence, GraphicsDevice::GetPendingSubmissionFence());
        }
    }

    UINT ActiveBaseSrv()
    {
        if (g_SimulationBound && g_SimulationSrvSlot != kFrames)
        {
            PinSimulationVolume();
            return kSimulationSrv + g_SimulationSrvSlot;
        }
        return kBaseSrv;
    }

    void CollectSimulationSrvs(UINT64 completedFence)
    {
        for (UINT i = 0; i < kFrames; ++i)
        {
            if (i != g_SimulationSrvSlot && g_SimulationSrvs[i].Fence <= completedFence)
            {
                g_SimulationSrvs[i] = {};
            }
        }
    }

    UINT FindSimulationSrvSlot()
    {
        const UINT64 completed = GraphicsDevice::GetCompletedFence();
        for (UINT i = 0; i < kFrames; ++i)
        {
            if (i != g_SimulationSrvSlot && g_SimulationSrvs[i].Fence <= completed)
            {
                return i;
            }
        }
        return kFrames;
    }

    void PublishSimulationVolume(UINT index, ComPtr<ID3D12Resource> volume)
    {
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = volume->GetDesc().Format;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture3D.MipLevels = 1;
        g_Device->CreateShaderResourceView(volume.Get(), &view, Cpu(kSimulationSrv + index));
        g_SimulationSrvs[index] = {std::move(volume), GraphicsDevice::GetPendingSubmissionFence()};
        g_SimulationSrvSlot = index;
    }

    // 切り替えは SRV の再作成をせず、描画ごとに使うスロットを選ぶだけにする。
    void SelectBaseVolume(bool simulation)
    {
        g_SimulationBound = simulation && SimulationVolume();
    }

    bool BeginSimulationUpload(const std::shared_ptr<const Science::CloudFieldSnapshot>& snapshot)
    {
        auto& upload = g_SimulationUpload;
        if (GraphicsDevice::GetCompletedFence() < upload.Fence ||
            snapshot->SizeX <= 0 || snapshot->SizeY <= 0 || snapshot->SizeZ <= 0 ||
            snapshot->ExtinctionHalf.size() != size_t(snapshot->SizeX) * snapshot->SizeY * snapshot->SizeZ)
        {
            return false;
        }
        const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16_FLOAT, snapshot->SizeX, snapshot->SizeY,
                                                      static_cast<UINT16>(snapshot->SizeZ), 1);
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT layout{};
        UINT64 bytes = 0;
        g_Device->GetCopyableFootprints(&desc, 0, 1, 0, &layout, nullptr, nullptr, &bytes);
        if (bytes == 0 || bytes == UINT64_MAX)
        {
            return false;
        }
        if (upload.Capacity < bytes)
        {
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
            const auto bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(bytes);
            ComPtr<ID3D12Resource> buffer;
            const D3D12_RANGE noRead{0, 0};
            void* mapped = nullptr;
            if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                                         D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                         IID_PPV_ARGS(&buffer))) ||
                FAILED(buffer->Map(0, &noRead, &mapped)))
            {
                return false;
            }
            if (upload.Buffer)
            {
                upload.Buffer->Unmap(0, nullptr);
            }
            buffer->SetName(L"Cloud Resolving Model Upload");
            upload.Buffer = std::move(buffer);
            upload.Mapped = static_cast<BYTE*>(mapped);
            upload.Capacity = bytes;
        }
        upload.Snapshot = snapshot;
        upload.Layout = layout;
        upload.RowsCopied = 0;
        return true;
    }

    void UpdateSimulationUpload(ID3D12GraphicsCommandList* commands)
    {
        auto& upload = g_SimulationUpload;
        const auto& footprint = upload.Layout.Footprint;
        const size_t rowBytes = size_t(footprint.Width) * sizeof(uint16_t);
        const size_t rowCount = size_t(footprint.Height) * footprint.Depth;
        constexpr size_t copyBudget = 256 * 1024;
        const size_t rowsPerFrame = (std::max)(size_t{1}, copyBudget / footprint.RowPitch);
        const size_t rowsToCopy = (std::min)(rowsPerFrame, rowCount - upload.RowsCopied);
        const auto* source = reinterpret_cast<const BYTE*>(upload.Snapshot->ExtinctionHalf.data());
        auto* destination = upload.Mapped + upload.Layout.Offset;
        if (rowBytes == footprint.RowPitch)
        {
            const size_t offset = upload.RowsCopied * rowBytes;
            memcpy(destination + offset, source + offset, rowsToCopy * rowBytes);
        }
        else
        {
            for (size_t row = upload.RowsCopied; row < upload.RowsCopied + rowsToCopy; ++row)
            {
                memcpy(destination + row * footprint.RowPitch, source + row * rowBytes, rowBytes);
            }
        }
        upload.RowsCopied += rowsToCopy;
        if (upload.RowsCopied != rowCount)
        {
            return;
        }
        const bool replaced = !g_SimulationSnapshot || g_SimulationSnapshot->SizeX != upload.Snapshot->SizeX ||
                              g_SimulationSnapshot->SizeY != upload.Snapshot->SizeY ||
                              g_SimulationSnapshot->SizeZ != upload.Snapshot->SizeZ;
        if (replaced)
        {
            if (SimulationVolume() && !GraphicsDevice::WaitForGpuIdle())
            {
                return;
            }
            // An idle wait cannot complete an open command list's fence.
            // Keep its descriptor and resource intact until submission.
            const UINT slot = FindSimulationSrvSlot();
            if (slot == kFrames)
            {
                return;
            }
            const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_DEFAULT);
            const auto desc = CD3DX12_RESOURCE_DESC::Tex3D(DXGI_FORMAT_R16_FLOAT, footprint.Width, footprint.Height,
                                                          static_cast<UINT16>(footprint.Depth), 1);
            ComPtr<ID3D12Resource> volume;
            if (FAILED(g_Device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc,
                                                         D3D12FixBufferState(&heap, &desc, kNoiseRead), nullptr,
                                                         IID_PPV_ARGS(&volume))))
            {
                return;
            }
            volume->SetName(L"Cloud Resolving Model Extinction");
            PublishSimulationVolume(slot, std::move(volume));
        }
        RenderProfiler::ScopedEvent profile("Cloud Simulation Upload", commands);
        auto* volume = SimulationVolume();
        Transition(commands, volume, kNoiseRead, D3D12_RESOURCE_STATE_COPY_DEST);
        const CD3DX12_TEXTURE_COPY_LOCATION target(volume, 0);
        const CD3DX12_TEXTURE_COPY_LOCATION staging(upload.Buffer.Get(), upload.Layout);
        commands->CopyTextureRegion(&target, 0, 0, 0, &staging, nullptr);
        Transition(commands, volume, D3D12_RESOURCE_STATE_COPY_DEST, kNoiseRead);
        PinSimulationVolume();
        upload.Fence = GraphicsDevice::GetPendingSubmissionFence();
        // Regular simulation ticks are compatible with accumulated history.
        // A replacement domain or rewind is not.
        if (replaced || upload.Snapshot->DomainWidthMeters != g_SimulationSnapshot->DomainWidthMeters ||
            upload.Snapshot->DomainHeightMeters != g_SimulationSnapshot->DomainHeightMeters ||
            upload.Snapshot->SimulatedSeconds < g_SimulationSnapshot->SimulatedSeconds)
        {
            ++g_SimulationHistoryRevision;
        }
        g_SimulationSnapshot = std::move(upload.Snapshot);
    }

    // Jendersie & d'Eon (2023) "An Approximate Mie Scattering Function for Fog and Cloud Rendering",
    // Eq. (4)-(7)。水滴の直径 d [µm] から HG + Draine 混合の係数を求める（適用範囲 5 < d < 50 µm）。
    XMFLOAT4 MiePhaseParameters(double diameterMicrometers)
    {
        const double d = std::clamp(diameterMicrometers, 5.0, 50.0);
        const double henyeyGreenstein = std::exp(-0.0990567 / (d - 1.67154));
        const double draine = std::exp(-2.20679 / (d + 3.91029) - 0.428934);
        const double alpha = std::exp(3.62489 - 8.29288 / (d + 5.52825));
        const double weight = std::exp(-0.599085 / (d - 0.641583) - 0.665888);
        return {static_cast<float>(henyeyGreenstein), static_cast<float>(draine), static_cast<float>(alpha),
                static_cast<float>(weight)};
    }

    SunVolumeMotion MakeSunVolumeMotion(const Constants& medium);
    bool CanRetainSunFootprint(const Constants& medium, const SunConstants& retained);

    // 雲底でカメラの影を中心にした太陽方向の格子。
    SunConstants PrepareSunVolume(const Constants& medium)
    {
        SunConstants sun{};
        sun.Light.w = g_Settings.SunOpticalDepthScale;
        sun.Sampling.z = static_cast<float>(g_Settings.ShaftSteps);
        sun.Sampling.w = g_Settings.MultipleScattering;
        // Gaussian optics integrates the same finite lobes directly for shadows and shafts.
        // A zero grid extent selects this path and invalidates the raymarch shadow cache.
        if (g_GaussianActive || !g_SunVolume || medium.Trace.z < 0.5f || medium.Shape.w <= 0)
        {
            return sun;
        }
        const auto direction = AtmosphereLut::ResolveSkySunDirection();
        if (direction.y < 0.025f)
        {
            return sun; // 地平線すれすれでは投影が発散するので雲層を直接積分する。
        }
        float bottom = FLT_MAX;
        float top = -FLT_MAX;
        for (UINT i = 0; i < medium.Quality.w; ++i)
        {
            const auto& layer = i == 0 ? medium.Layer : medium.AdditionalLayers[i - 1].Layer;
            if (layer.z > 0 && layer.w > 0 && layer.y > layer.x)
            {
                bottom = (std::min)(bottom, layer.x);
                top = (std::max)(top, layer.y);
            }
        }
        if (top <= bottom)
        {
            return sun;
        }
        XMMATRIX view = XMMatrixIdentity(), projection = XMMatrixIdentity();
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        XMFLOAT3 eye;
        XMStoreFloat3(&eye, XMMatrixInverse(nullptr, view).r[3]);
        const float radius = (std::max)(top - bottom, std::abs(bottom - eye.y));
        const float width = (std::max)(0.1f, (std::min)(6.0f * radius, 2.0f * medium.Trace.x));
        const float resolution = static_cast<float>(g_Settings.ShadowResolution);
        const float texel = width / resolution;
        const float slopeX = direction.x / direction.y;
        const float slopeZ = direction.z / direction.y;
        // 光線に沿って雲底へ投影する。中心をテクセルに固定してカメラの微小移動で影が泳ぐのを防ぐ。
        const float offset = bottom - (std::min)(eye.y, top);
        const float x = eye.x + slopeX * offset;
        const float z = eye.z + slopeZ * offset;
        sun.Grid = {std::round(x / texel) * texel, std::round(z / texel) * texel, bottom, top};
        const auto& prior = g_SunVolumeLayout;
        // A tiny oscillation across a half texel otherwise toggles two warped
        // lattices and forces a complete 3D rebuild. Hold only on the same
        // projection and never more than 1/32 texel past the usual threshold.
        const float limit = texel * (0.5f + 1.0f / 32.0f);
        const bool holdX = sun.Grid.x != prior.Grid.x && std::abs(x - prior.Grid.x) <= limit;
        const bool holdZ = sun.Grid.y != prior.Grid.y && std::abs(z - prior.Grid.y) <= limit;
        if ((holdX || holdZ) && g_SunVolumeComplete && prior.Sampling.x == resolution && prior.Light.z == width &&
            prior.Light.x == slopeX && prior.Light.y == slopeZ && prior.Grid.z == bottom && prior.Grid.w == top &&
            prior.Sampling.y == static_cast<float>(g_Settings.ShadowSlices))
        {
            // If any stripe is from an older wind/evolution/simulation state,
            // preserving the layout would replace a fresh redraw with stale rows.
            const SunVolumeMotion motion = MakeSunVolumeMotion(medium);
            if (std::all_of(g_SunVolumeMotions.begin(), g_SunVolumeMotions.end(),
                            [&](const auto& row) { return memcmp(&motion, &row, sizeof(motion)) == 0; }))
            {
                if (holdX)
                    sun.Grid.x = prior.Grid.x;
                if (holdZ)
                    sun.Grid.y = prior.Grid.y;
            }
        }
        sun.Light = {slopeX, slopeZ, width, g_Settings.SunOpticalDepthScale};
        sun.Sampling.x = resolution;
        sun.Sampling.y = static_cast<float>(g_Settings.ShadowSlices);
        // Above/below the stack, even a tiny height oscillation changes width and
        // defeats centre-only hysteresis. Bound displacement against the layout
        // actually written, not the last camera sample (no accumulated drift).
        if (g_SunVolumeComplete && width != prior.Light.z && prior.Sampling.x == resolution)
        {
            const float tolerance = (std::min)(width, prior.Light.z) / (32.0f * resolution);
            if (std::abs(width - prior.Light.z) <= tolerance &&
                std::abs(sun.Grid.x - prior.Grid.x) <= tolerance &&
                std::abs(sun.Grid.y - prior.Grid.y) <= tolerance)
            {
                // For u=x/(w+2|x|), |du/dx|<=1/w and |du/dw|<=1/(8w).
                // At ANY receiver the retained address shifts <=9/256 texel per axis.
                SunConstants retained = sun;
                retained.Grid.x = prior.Grid.x;
                retained.Grid.y = prior.Grid.y;
                retained.Light.z = prior.Light.z;
                if (CanRetainSunFootprint(medium, retained))
                    return retained;
            }
        }
        return sun;
    }

    SunVolumeLayout MakeSunVolumeLayout(const Constants& medium, const SunConstants& sun)
    {
        SunVolumeLayout layout{};
        layout.VolumeRevision = g_SimulationBound ? g_SimulationHistoryRevision : g_AppliedCustomNoise;
        layout.Seed = g_GeneratedSeed; // 雲解像モデルの輪郭も詳細ノイズを使う。
        layout.Layer = medium.Layer;
        layout.Shape = medium.Shape;
        for (UINT i = 0; i + 1 < medium.Quality.w; ++i)
        {
            layout.AdditionalLayers[i][0] = medium.AdditionalLayers[i].Layer;
            layout.AdditionalLayers[i][1] = medium.AdditionalLayers[i].Shape;
        }
        layout.Simulation = medium.Simulation;
        layout.SimulationVertical = medium.SimulationVertical;
        layout.SimulationVertical.w = 0; // 空の光の遮りは消散係数に影響しない。
        layout.SimulationSampling = medium.SimulationSampling;
        layout.Grid = sun.Grid;
        // 格子が保持するのは倍率適用前の光学的厚さ。光芒の刻みや散乱設定も読み出し側だけで使う。
        layout.Light = {sun.Light.x, sun.Light.y, sun.Light.z, 0};
        layout.Sampling = {sun.Sampling.x, sun.Sampling.y, 0, 0};
        layout.LayerCount = medium.Quality.w;
        return layout;
    }

    SunVolumeMotion MakeSunVolumeMotion(const Constants& medium)
    {
        SunVolumeMotion motion{};
        motion.Wind[0] = medium.Wind;
        if (g_SimulationBound && g_SimulationSnapshot)
        {
            motion.SimulationVersion = g_SimulationSnapshot->Version;
        }
        else
        {
            motion.Evolution = medium.Evolution;
            for (UINT i = 1; i < medium.Quality.w; ++i)
            {
                motion.Wind[i] = medium.AdditionalLayers[i - 1].Wind;
            }
        }
        return motion;
    }

    bool CanRetainSunFootprint(const Constants& medium, const SunConstants& retained)
    {
        // Refuse density/seed, simulation, resource, projection or sampling changes,
        // even if the candidate centre/width would fit. All stripes must be current.
        const SunVolumeLayout layout = MakeSunVolumeLayout(medium, retained);
        if (memcmp(&layout, &g_SunVolumeLayout, sizeof(layout)) != 0)
            return false;
        const SunVolumeMotion motion = MakeSunVolumeMotion(medium);
        for (const auto& stripe : g_SunVolumeMotions)
        {
            if (memcmp(&motion, &stripe, sizeof(motion)) != 0)
                return false;
        }
        return true;
    }

    void DispatchSunVolume(ID3D12GraphicsCommandList* commands, UINT index, const Constants& medium,
                           const SunConstants& sun)
    {
        if (sun.Sampling.x == 0)
        {
            g_SunVolumeComplete = false;
            return;
        }
        const SunVolumeMotion motion = MakeSunVolumeMotion(medium);
        const SunVolumeLayout layout = MakeSunVolumeLayout(medium, sun);
        const bool sameLayout = memcmp(&layout, &g_SunVolumeLayout, sizeof(layout)) == 0;
        UINT rowStride = 1;
        UINT rowPhase = 0;
        if (sameLayout && g_SunVolumeComplete)
        {
            g_SunVolumeUpdatePhase = (g_SunVolumeUpdatePhase + 1) % kSunVolumeUpdateFrames;
            rowStride = kSunVolumeUpdateFrames;
            rowPhase = g_SunVolumeUpdatePhase;
            auto& previous = g_SunVolumeMotions[rowPhase];
            if (memcmp(&motion, &previous, sizeof(motion)) == 0)
            {
                return; // 同じ密度場。UAV への遷移も不要。
            }
            previous = motion;
        }
        else
        {
            g_SunVolumeLayout = layout;
            g_SunVolumeMotions.fill(motion);
            g_SunVolumeComplete = true;
        }
        RenderProfiler::ScopedEvent profile("Cloud Sun Optical Depth", commands);
        Transition(commands, g_SunVolume.Get(), kNoiseRead, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        commands->SetComputeRootSignature(g_SunRoot.Get());
        commands->SetPipelineState(g_SunPso.Get());
        commands->SetComputeRootDescriptorTable(0, Gpu(ActiveBaseSrv()));
        commands->SetComputeRootDescriptorTable(1, Gpu(kDetailSrv));
        commands->SetComputeRootDescriptorTable(2, Gpu(RendererState::g_kCLOUD_SUN_UAV));
        commands->SetComputeRootConstantBufferView(3, g_Constants->GetGPUVirtualAddress() + index * kConstantStride);
        const UINT update[2] = {rowStride, rowPhase};
        commands->SetComputeRoot32BitConstants(4, 2, update, 0);
        const UINT groups = (static_cast<UINT>(sun.Sampling.x) + 7) / 8;
        const UINT rowGroups = (groups + rowStride - 1 - rowPhase) / rowStride; // phase から stride おきの行ブロック数
        if (rowGroups > 0)
        {
            commands->Dispatch(groups, rowGroups, 1);
        }
        Transition(commands, g_SunVolume.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, kNoiseRead);
    }

    // 形状ソースが Simulation のときの定数。モデルの SI 単位からワールド単位へ換算する。
    void FillSimulationConstants(Constants& constants)
    {
        const auto& atmosphere = Science::ScienceEngine::Atmosphere();
        const auto& snapshot = g_SimulationSnapshot;
        constants.Quality.w = 1;
        if (!snapshot || snapshot->DomainWidthMeters <= 0.0)
        {
            constants.Layer = {0, 1, 0, 0};
            return;
        }
        const double metersPerUnit = atmosphere.MetersPerWorldUnit;
        const double width = snapshot->DomainWidthMeters / metersPerUnit;
        const double height = snapshot->DomainHeightMeters / metersPerUnit;
        const double ground = atmosphere.GroundWorldHeight;
        // 雲のある高さだけをレイマーチの範囲にする（上下に半セルの余白を取り、補間の裾を含める）。
        const double halfCell = 0.5 * snapshot->DomainHeightMeters / snapshot->SizeY / metersPerUnit;
        const bool cloudy = snapshot->CloudTopMeters > snapshot->CloudBottomMeters;
        const float bottom = static_cast<float>(ground + snapshot->CloudBottomMeters / metersPerUnit - halfCell);
        const float top = static_cast<float>(ground + snapshot->CloudTopMeters / metersPerUnit + halfCell);
        constants.Layer = cloudy ? XMFLOAT4{bottom, top, 1, 1} : XMFLOAT4{0, 1, 0, 0};
        // σ_ext [1/m] に (m / ワールド単位) を掛けると、ワールド単位あたりの消散係数になる。
        // 詳細ノイズ（Worley fBm）は 1 周期に最大 4 個のこぶを持つので、周期をこぶの大きさの 4 倍にする。
        const double billowPeriod = 4.0 * g_Settings.SimulationBillowMeters / metersPerUnit;
        const float billowScale = static_cast<float>(1.0 / billowPeriod);
        constants.Shape = {0, billowScale, g_Settings.SimulationErosion, static_cast<float>(metersPerUnit)};
        // 計算領域は一般風で流される（モデルは風と一緒に動く座標系で解いている）。
        const double direction = atmosphere.WindDirectionDegrees * (3.14159265358979323846 / 180.0);
        const double drift = atmosphere.WindSpeedMetersPerSecond * snapshot->SimulatedSeconds;
        const auto offsets = CloudWind::SimulationOffsets(drift * cos(direction), drift * sin(direction),
                                                           snapshot->DomainWidthMeters, metersPerUnit, billowScale);
        constants.Wind = XMFLOAT4(offsets.data());
        constants.Optics = MiePhaseParameters(snapshot->EffectiveDiameterMicrometers);
        constants.Simulation = {static_cast<float>(-0.5 * width), static_cast<float>(-0.5 * width),
                                static_cast<float>(1.0 / width), g_Settings.TileSimulation ? 1.0f : 2.0f};
        constants.SimulationVertical = {static_cast<float>(ground), static_cast<float>(1.0 / height),
                                        g_Settings.SimulationEdgeSoftness, g_Settings.SimulationSkyOcclusion};
        // 単一領域モードでは繰り返しがないので、ずらさない（領域の位置がずれて見えるのを避ける）。
        const float warp = g_Settings.TileSimulation ? g_Settings.TileWarpStrength : 0.0f;
        constants.SimulationSampling = {warp, 1.0f / g_Settings.TileWarpPeriod,
                                        static_cast<float>(g_Settings.SimulationFilter),
                                        g_Settings.DetailEdgeExtinction};
    }
} // 名前空間

namespace
{
    // 時間方向の蓄積：前フレームの History が今フレームでも使えるか判定し、再投影用の行列を渡す。
    // デバッグ表示は 1 フレームの値をそのまま見たいので、ジッターも蓄積も使わない。
    void FillTemporalConstants(Constants& constants, UINT index, UINT cloudWidth, UINT cloudHeight,
                               bool gaussian = false)
    {
        XMMATRIX view = XMMatrixIdentity();
        XMMATRIX projection = XMMatrixIdentity();
        Camera::GetCameraMatrices(Camera::GetCameraEntity(), view, projection);
        XMFLOAT4X4 viewProjection{};
        XMStoreFloat4x4(&viewProjection, XMMatrixTranspose(view * projection));

        const bool normal = constants.Quality.z == static_cast<UINT>(CloudDebug::Normal);
        g_PreparedCloudHistory = {g_SimulationBound ? g_SimulationHistoryRevision : g_AppliedCustomNoise,
                                  g_SimulationBound ? 0u : g_GeneratedSeed, g_SimulationBound, normal};
        // Gaussian motion has no per-lobe reprojection vectors; resolve the current frame only.
        const bool temporal = g_Settings.TemporalAccumulation && normal && !gaussian;
        const auto& history = g_Frames[g_HistoryIndex];
        g_UseHistory = temporal && g_HistoryReady && g_HistoryIndex != index && history.History &&
                       history.Width == cloudWidth && history.Height == cloudHeight &&
                       g_PreparedCloudHistory == g_LastCloudHistory;
        // 消費した。今フレームの Render が書き終えたら立て直す（描かなかったフレームの後は履歴を捨てる）。
        g_HistoryReady = false;

        constants.PreviousViewProjection = g_UseHistory ? g_PreviousViewProjection : viewProjection;
        // ジッターの強さ 0 は従来どおり決定的な（フレーム間で変わらない）レイマーチにする。検証もこれに頼る。
        const bool animatedJitter = temporal && g_Settings.JitterStrength > 0.0f;
        constants.Temporal = {static_cast<float>(g_TemporalFrame), g_UseHistory ? kHistoryBlend : 0.0f,
                              animatedJitter ? 1.0f : 0.0f, g_Settings.EffectiveShaftContrast()};
        g_PreviousViewProjection = viewProjection;
        g_TemporalFrame = (g_TemporalFrame + 1) & 1023u;
    }
    void SmoothPeriodicVolume3D(vector<float>& values, int extent)
    {
        const size_t n = static_cast<size_t>(extent);
        const size_t total = n * n * n;
        if (extent <= 1 || values.size() != total)
        {
            return;
        }
        vector<float> scratch(total);
        const auto indexOf = [n](size_t x, size_t y, size_t z) -> size_t {
            return (z * n + y) * n + x;
        };

        // X 方向パス
        for (size_t z = 0; z < n; ++z)
        {
            for (size_t y = 0; y < n; ++y)
            {
                for (size_t x = 0; x < n; ++x)
                {
                    const size_t prevX = (x + n - 1) % n;
                    const size_t nextX = (x + 1) % n;
                    scratch[indexOf(x, y, z)] = 0.25f * values[indexOf(prevX, y, z)] +
                                                0.50f * values[indexOf(x, y, z)] +
                                                0.25f * values[indexOf(nextX, y, z)];
                }
            }
        }
        // Y 方向パス
        for (size_t z = 0; z < n; ++z)
        {
            for (size_t y = 0; y < n; ++y)
            {
                const size_t prevY = (y + n - 1) % n;
                const size_t nextY = (y + 1) % n;
                for (size_t x = 0; x < n; ++x)
                {
                    values[indexOf(x, y, z)] = 0.25f * scratch[indexOf(x, prevY, z)] +
                                               0.50f * scratch[indexOf(x, y, z)] +
                                               0.25f * scratch[indexOf(x, nextY, z)];
                }
            }
        }
        // Z 方向パス
        for (size_t z = 0; z < n; ++z)
        {
            const size_t prevZ = (z + n - 1) % n;
            const size_t nextZ = (z + 1) % n;
            for (size_t y = 0; y < n; ++y)
            {
                for (size_t x = 0; x < n; ++x)
                {
                    scratch[indexOf(x, y, z)] = 0.25f * values[indexOf(x, y, prevZ)] +
                                                0.50f * values[indexOf(x, y, z)] +
                                                0.25f * values[indexOf(x, y, nextZ)];
                }
            }
        }
        values.swap(scratch);
    }

    // プロシージャルノイズや画像由来の 3D ボリュームは 0/1 に強く二極化している場合があり、
    // CloudSolidNoise の 3 オクターブ合成と二重の閾値処理が重なると「灰色の薄い層」と
    // 「白い飽和ブロック」の二層に分かれやすい。組み込み Perlin-Worley と同等の連続分布へ整える。
    void NormalizeCustomBaseNoiseVolume(vector<float>& values, int extent)
    {
        if (values.empty() || extent <= 0)
        {
            return;
        }
        auto computeStats = [&](double& outMean, double& outStdDev, double& outExtremeRatio) {
            double sum = 0.0;
            double sumSq = 0.0;
            size_t extremeCount = 0;
            for (float raw : values)
            {
                const double v = static_cast<double>(clamp(raw, 0.0f, 1.0f));
                sum += v;
                sumSq += v * v;
                if (v <= 0.05 || v >= 0.95)
                {
                    ++extremeCount;
                }
            }
            const double invCount = 1.0 / static_cast<double>(values.size());
            outMean = sum * invCount;
            const double variance = (std::max)(0.0, sumSq * invCount - outMean * outMean);
            outStdDev = std::sqrt(variance);
            outExtremeRatio = static_cast<double>(extremeCount) * invCount;
        };

        double mean = 0.0;
        double stdDev = 0.0;
        double extremeRatio = 0.0;
        computeStats(mean, stdDev, extremeRatio);
        if (stdDev < 1e-4)
        {
            return;
        }

        if (extremeRatio > 0.20 || stdDev > 0.24)
        {
            SmoothPeriodicVolume3D(values, extent);
            computeStats(mean, stdDev, extremeRatio);
            if (stdDev < 1e-4)
            {
                return;
            }
        }

        const float targetStdDev = static_cast<float>(std::clamp(stdDev, 0.11, 0.15));
        const float invStdDev = static_cast<float>(1.0 / stdDev);
        const float meanFloat = static_cast<float>(mean);
        for (float& raw : values)
        {
            const float clamped = clamp(raw, 0.0f, 1.0f);
            const float normalized = (clamped - meanFloat) * invStdDev * targetStdDev;
            // tanh によるソフトリミットで両端の 0/1 飽和を防ぎ、雲縁の連続グラデーションを維持する。
            raw = clamp(0.50f + 0.45f * std::tanh(normalized / 0.45f), 0.04f, 0.96f);
        }
    }
}

void CloudRenderer::SetCustomBaseNoise(const vector<float>& density, int extent, const string& label)
{
    if (extent <= 0 || density.size() != size_t(extent) * extent * extent)
    {
        return;
    }
    ProcStudio::Volume volume;
    volume.Extent = extent;
    volume.Density = density;
    g_CustomNoise = ProceduralIO::Resample(volume, kBaseExtent).Density;
    NormalizeCustomBaseNoiseVolume(g_CustomNoise, kBaseExtent);
    ++g_CustomNoiseRequest;
    g_CustomLabel = label;
    g_CustomActive = true;
    g_CustomPending = true;
}

void CloudRenderer::ClearCustomBaseNoise()
{
    g_CustomNoise.clear();
    g_CustomLabel.clear();
    g_CustomActive = false;
    g_CustomPending = false;
    g_NoiseDirty = true; // 組み込みの形状ノイズへ戻す
}

bool CloudRenderer::HasCustomBaseNoise()
{
    return g_CustomActive;
}

bool CloudRenderer::Initialize(ID3D12Device* device, ID3D12DescriptorHeap* heap, UINT increment)
{
    Shutdown();
    if (!device || !heap || !increment)
    {
        return false;
    }
    g_Device = device;
    g_Heap = heap;
    g_Increment = increment;
    g_SimulationBound = false;
    g_SimulationSnapshot.reset();
    // 雲の初期化に失敗しても、有効な null ボリュームにより遅延描画パイプラインを利用可能に保つ。
    D3D12_SHADER_RESOURCE_VIEW_DESC nullVolume{};
    nullVolume.Format = DXGI_FORMAT_R8_UNORM;
    nullVolume.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
    nullVolume.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    nullVolume.Texture3D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &nullVolume, Cpu(kBaseSrv));
    device->CreateShaderResourceView(nullptr, &nullVolume, Cpu(kDetailSrv));
    nullVolume.Format = DXGI_FORMAT_R16_FLOAT;
    device->CreateShaderResourceView(nullptr, &nullVolume, Cpu(RendererState::g_kCLOUD_SUN_SRV));
    for (UINT i = 0; i < kFrames; ++i)
    {
        device->CreateShaderResourceView(nullptr, &nullVolume, Cpu(kSimulationSrv + i));
    }

    // 後続の雲パイプラインやノイズ確保に失敗しても、ゼロ埋めの CBV は有効なままにする。
    const auto upload = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_UPLOAD);
    const auto buffer = CD3DX12_RESOURCE_DESC::Buffer(kConstantStride * kFrames);
    if (FAILED(device->CreateCommittedResource(&upload, D3D12_HEAP_FLAG_NONE, &buffer,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr, IID_PPV_ARGS(&g_Constants))))
    {
        return false;
    }
    const D3D12_RANGE noReads{0, 0};
    if (FAILED(g_Constants->Map(0, &noReads, reinterpret_cast<void**>(&g_Mapped))))
    {
        return false;
    }
    memset(g_Mapped, 0, kConstantStride * kFrames);

    D3D12_SHADER_RESOURCE_VIEW_DESC nullSkyAmbient{};
    nullSkyAmbient.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    nullSkyAmbient.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    nullSkyAmbient.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    nullSkyAmbient.Texture2D.MipLevels = 1;
    device->CreateShaderResourceView(nullptr, &nullSkyAmbient, Cpu(RendererState::g_kCLOUD_SKY_AMBIENT_NULL_SRV));

    CD3DX12_DESCRIPTOR_RANGE ranges[11];
    CD3DX12_ROOT_PARAMETER params[13];
    for (UINT i = 0; i < 6; ++i)
    {
        ranges[i].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 30 + i);
        params[i].InitAsDescriptorTable(1, &ranges[i], D3D12_SHADER_VISIBILITY_PIXEL);
    }
    params[6].InitAsConstantBufferView(0, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[7].InitAsConstantBufferView(1, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    params[8].InitAsConstantBufferView(9, 0, D3D12_SHADER_VISIBILITY_PIXEL);
    // t36：前フレームの蓄積結果（CloudResolvePS だけが読む）
    ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 36);
    params[9].InitAsDescriptorTable(1, &ranges[6], D3D12_SHADER_VISIBILITY_PIXEL);
    // 10：大気 LUT（t40/t41 と遠景のかすみの t40 space1。後処理のルート引数 26 と同じ並び）。
    // CloudCompositePS が雲の手前の高さフォグと大気のかすみに使う。
    ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 2, 40);
    ranges[8].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 40, 1);
    params[10].InitAsDescriptorTable(2, &ranges[7], D3D12_SHADER_VISIBILITY_PIXEL);
    ranges[9].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 37);
    params[11].InitAsDescriptorTable(1, &ranges[9], D3D12_SHADER_VISIBILITY_PIXEL);
    ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, 1, 41, 1);
    params[12].InitAsDescriptorTable(1, &ranges[10], D3D12_SHADER_VISIBILITY_PIXEL);
    CD3DX12_STATIC_SAMPLER_DESC samplers[2] = {
        CD3DX12_STATIC_SAMPLER_DESC(3, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_WRAP,
                                    D3D12_TEXTURE_ADDRESS_MODE_WRAP, D3D12_TEXTURE_ADDRESS_MODE_WRAP),
        // s4：履歴の再投影用（画面端で反対側を読まない）
        CD3DX12_STATIC_SAMPLER_DESC(4, D3D12_FILTER_MIN_MAG_MIP_LINEAR, D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
                                    D3D12_TEXTURE_ADDRESS_MODE_CLAMP, D3D12_TEXTURE_ADDRESS_MODE_CLAMP)};
    for (auto& sampler : samplers)
    {
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;
    }
    CD3DX12_ROOT_SIGNATURE_DESC drawDesc(_countof(params), params, 2, samplers,
                                         D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT);
    if (!CreateRoot(drawDesc, g_DrawRoot))
    {
        return false;
    }
    CD3DX12_DESCRIPTOR_RANGE noiseRange(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, 1, 0);
    CD3DX12_ROOT_PARAMETER noiseParams[2];
    noiseParams[0].InitAsDescriptorTable(1, &noiseRange);
    noiseParams[1].InitAsConstants(2, 0);
    CD3DX12_ROOT_SIGNATURE_DESC noiseDesc(2, noiseParams);
    if (!CreateRoot(noiseDesc, g_NoiseRoot))
    {
        return false;
    }
    if (!LoadCompute(L"shader/hlsl/build/GenerateCloudBaseNoiseCS.cso", g_BasePso, g_NoiseRoot.Get()) ||
        !LoadCompute(L"shader/hlsl/build/GenerateCloudDetailNoiseCS.cso", g_DetailPso, g_NoiseRoot.Get()) ||
        !LoadGraphics(L"shader/hlsl/build/CloudRaymarchPS.cso", DXGI_FORMAT_R16G16B16A16_FLOAT, CloudPass::Raymarch,
                      g_RaymarchPso) ||
        !LoadGraphics(L"shader/hlsl/build/CloudResolvePS.cso", DXGI_FORMAT_R16G16B16A16_FLOAT, CloudPass::Resolve,
                      g_ResolvePso) ||
        !LoadGraphics(L"shader/hlsl/build/CloudCompositePS.cso", DXGI_FORMAT_R16G16B16A16_FLOAT, CloudPass::Composite,
                      g_CompositeHdrPso) ||
        !LoadGraphics(L"shader/hlsl/build/CloudCompositePS.cso", DXGI_FORMAT_R8G8B8A8_UNORM, CloudPass::Composite,
                      g_CompositeLdrPso) ||
        !CreateNoise(128, kBaseSrv, kBaseUav, g_BaseNoise) || !CreateNoise(32, kDetailSrv, kDetailUav, g_DetailNoise))
    {
        WriteGraphicsLog("Cloud: initialization failed; rendering disabled.\n");
        return false;
    }
    if (!CreateSunVolume())
    {
        WriteGraphicsLog("Cloud: sun volume unavailable, using light ray marching.\n");
    }
    // 反射の雲は任意機能。作れなくても画面の雲は描き、反射は空だけにする。
    if (!LoadGraphics(L"shader/hlsl/build/CloudPanoramaPS.cso", kPanoramaFormat, CloudPass::Panorama, g_PanoramaPso))
    {
        g_PanoramaPso.Reset();
        WriteGraphicsLog("Cloud: reflection panorama unavailable; reflections show the sky without clouds.\n");
    }
    g_BaseNoise->SetName(L"Periodic Cloud Base Noise");
    g_DetailNoise->SetName(L"Periodic Cloud Detail Noise");
    g_Available = true;
    return true;
}

void CloudRenderer::Shutdown()
{
    g_Available = false;
    if (g_Constants && g_Mapped)
    {
        g_Constants->Unmap(0, nullptr);
    }
    g_Mapped = nullptr;
    g_Frames = {};
    g_HistoryReady = false;
    g_UseHistory = false;
    g_LastWeather = {};
    g_PreparedCloudHistory = {};
    g_LastCloudHistory = {};
    g_AppliedCustomNoise = 0;
    g_SimulationHistoryRevision = 0;
    g_CustomUploads = {};
    g_CustomPending = g_CustomActive; // 再初期化後に再アップロードする
    g_Constants.Reset();
    g_BaseNoise.Reset();
    g_DetailNoise.Reset();
    g_SimulationSrvs = {};
    g_SimulationSrvSlot = kFrames;
    if (g_SimulationUpload.Buffer)
    {
        g_SimulationUpload.Buffer->Unmap(0, nullptr);
    }
    g_SimulationUpload = {};
    g_SimulationSnapshot.reset();
    g_SimulationBound = false;
    g_RaymarchPso.Reset();
    g_ResolvePso.Reset();
    g_CompositeHdrPso.Reset();
    g_CompositeLdrPso.Reset();
    g_PanoramaPso.Reset();
    g_Panorama.Reset();
    g_PanoramaRtvHeap.Reset();
    g_PanoramaValid = false;
    g_BasePso.Reset();
    g_DetailPso.Reset();
    g_DrawRoot.Reset();
    g_NoiseRoot.Reset();
    g_SunVolume.Reset();
    g_SunVolumeComplete = false;
    g_SunPso.Reset();
    g_SunRoot.Reset();
    g_Device.Reset();
    g_Heap.Reset();
    g_RtvStart = {};
    g_NoiseDirty = true;
    g_GenerationCount = 0;
    g_Wind = {};
    g_GaussianActive = false;
    g_GaussianSeconds = 0.0;
    g_GaussianSeed = 0;
}

void CloudRenderer::Resize(D3D12_CPU_DESCRIPTOR_HANDLE start, UINT increment)
{
    g_Frames = {};
    g_HistoryReady = false;
    g_UseHistory = false;
    g_RtvStart = start;
    g_RtvIncrement = increment;
}

CloudSettings& CloudRenderer::GetSettings()
{
    return g_Settings;
}

void CloudRenderer::GenerateNoise(uint32_t seed)
{
    g_Settings.Seed = seed;
    g_NoiseDirty = true;
}

bool CloudRenderer::IsAvailable()
{
    return g_Available;
}

bool CloudRenderer::IsActive()
{
    return g_Available && CloudsEnabled();
}

UINT CloudRenderer::GetNoiseGenerationCount()
{
    return g_GenerationCount;
}

ID3D12Resource* CloudRenderer::GetCloudResource(UINT frame)
{
    return g_Frames[frame % kFrames].Color.Get();
}

ID3D12Resource* CloudRenderer::GetRenderedCloudResource(UINT frame)
{
    if (!g_RenderedValid || g_RenderedIndex != frame % kFrames)
    {
        return nullptr;
    }
    return g_Frames[g_RenderedIndex].History.Get();
}

ID3D12Resource* CloudRenderer::GetRenderedCloudDepth(UINT frame)
{
    return GetRenderedCloudResource(frame) ? g_Frames[g_RenderedIndex].Depth.Get() : nullptr;
}

ID3D12Resource* CloudRenderer::GetSunOpticalDepth()
{
    return g_SunVolume.Get();
}

ID3D12Resource* CloudRenderer::GetBaseNoiseResource()
{
    return g_BaseNoise.Get();
}

void CloudRenderer::PrepareLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex, UINT width, UINT height,
                                    float deltaTime)
{
    if (!g_Available || !commands)
    {
        return;
    }
    g_Settings.Validate();
    const UINT index = frameIndex % kFrames;
    const UINT cloudWidth = max(1u, static_cast<UINT>(ceilf(width * g_Settings.ResolutionScale)));
    const UINT cloudHeight = max(1u, static_cast<UINT>(ceilf(height * g_Settings.ResolutionScale)));
    ID3D12DescriptorHeap* heaps[] = {g_Heap.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    const bool cloudsEnabled = CloudsEnabled();
    CollectSimulationSrvs(GraphicsDevice::GetCompletedFence());
    if (cloudsEnabled && (g_NoiseDirty || g_GeneratedSeed != g_Settings.Seed))
    {
        RenderProfiler::ScopedEvent profile("Cloud Noise Generation", commands);
        DispatchNoise(commands, g_BaseNoise.Get(), g_BasePso.Get(), kBaseUav, 128);
        DispatchNoise(commands, g_DetailNoise.Get(), g_DetailPso.Get(), kDetailUav, 32);
        g_GeneratedSeed = g_Settings.Seed;
        g_AppliedCustomNoise = 0; // Built-in volume is bound until a custom upload succeeds.
        g_NoiseDirty = false;
        ++g_GenerationCount;
        g_CustomPending = g_CustomActive; // 組み込みディスパッチが独自ボリュームを上書きした
    }
    if (g_CustomActive && g_CustomPending)
    {
        RenderProfiler::ScopedEvent profile("Cloud Custom Noise Upload", commands);
        if (UploadCustomNoise(commands, index))
        {
            g_AppliedCustomNoise = g_CustomNoiseRequest;
            g_CustomPending = false;
        }
    }
    const bool simulation = UsesSimulatedClouds();
    if (simulation && cloudsEnabled)
    {
        if (!g_SimulationUpload.Snapshot)
        {
            const auto latest = Science::ScienceEngine::Clouds().Snapshot();
            if (latest && (!g_SimulationSnapshot || latest->Version != g_SimulationSnapshot->Version))
            {
                BeginSimulationUpload(latest);
            }
        }
        if (g_SimulationUpload.Snapshot)
        {
            RenderProfiler::ScopedEvent profile("Cloud Simulation Staging", nullptr);
            UpdateSimulationUpload(commands);
        }
    }
    else
    {
        g_SimulationUpload.Snapshot.reset();
    }
    SelectBaseVolume(simulation && g_SimulationSnapshot);
    // Evolution driven by this procedural wind follows actual advection.
    // The physical simulation's independent buoyancy and timestep are unaffected.
    CloudWeather::Drive weather;
    if (cloudsEnabled && !simulation && RenderQuality::HasProceduralWeather())
    {
        const auto& sample = RenderQuality::GetWeatherSample();
        weather = CloudWeather::Resolve(sample.CloudCoverage, sample.RegionalWindX, sample.RegionalWindZ,
                                        Science::ScienceEngine::Atmosphere().MetersPerWorldUnit);
    }
    if (weather.CutsHistory(g_LastWeather))
    {
        g_HistoryReady = false;
        g_PanoramaValid = false;
    }
    g_LastWeather = weather;
    const auto wind = weather.Wind(g_Settings);
    const auto windDirection = CloudWind::Advance(g_Wind, wind.X, wind.Z, wind.Speed, deltaTime);
    CloudBuffer buffer{};
    Constants& constants = buffer.Medium;
    constants.Layer = ResolveLayerForRendering(g_Settings);
    constants.Layer.z = weather.Coverage(constants.Layer.z);
    constants.Shape = {g_Settings.BaseScale, g_Settings.DetailScale, g_Settings.DetailStrength, g_Settings.Extinction};
    constants.Lighting = {g_Settings.PhaseG, g_Settings.AmbientStrength, g_Settings.PowderStrength,
                          g_Settings.JitterStrength};
    constants.Wind = XMFLOAT4(CloudWind::ProceduralOffsets(g_Wind, g_Settings.BaseScale, g_Settings.DetailScale).data());
    for (int index = 1; index < g_Settings.LayerCount; ++index)
    {
        const auto& layer = g_Settings.Layer(index);
        if (!layer.LayerEnabled)
        {
            continue;
        }
        auto& target = constants.AdditionalLayers[index - 1];
        target.Layer = ResolveLayerForRendering(layer);
        target.Layer.z = weather.Coverage(target.Layer.z);
        target.Shape = {layer.BaseScale, layer.DetailScale, layer.DetailStrength, 0};
        target.Wind = XMFLOAT4(CloudWind::ProceduralOffsets(g_Wind, layer.BaseScale, layer.DetailScale).data());
    }
    constants.Quality = {static_cast<UINT>(g_Settings.ViewSteps), static_cast<UINT>(g_Settings.LightSteps),
                         static_cast<UINT>(g_Settings.Debug), static_cast<UINT>(g_Settings.LayerCount)};
    constants.Extent = {static_cast<float>(width), static_cast<float>(height), static_cast<float>(cloudWidth),
                        static_cast<float>(cloudHeight)};
    constants.Trace = {g_Settings.MaxTraceDistance, g_Settings.NoiseSlice, static_cast<float>(cloudsEnabled),
                       static_cast<float>(g_Settings.CastShadows)};
    const auto evolution = CloudWind::Evolution(g_Wind, g_Settings.BaseScale, g_Settings.DetailScale);
    constants.Evolution = {evolution[0], windDirection.X, windDirection.Z, evolution[1]};
    if (g_SimulationBound)
    {
        constants.Lighting.z = 0; // パウダー効果は経験的な補正なので、物理モードでは使わない
        FillSimulationConstants(constants);
    }
    else if (!simulation)
    {
        // ノイズ雲は Mie 係数を使わない。雲の形状・消散は変えず、照明だけを大気の高度 [m] に合わせる。
        // シミュレーションの最初の場が未到着なら従来のフォールバックを保つ。
        const auto& atmosphere = Science::ScienceEngine::Atmosphere();
        constants.Optics = {atmosphere.GroundWorldHeight, atmosphere.MetersPerWorldUnit, 0, 0};
    }
    const bool gaussian = g_Settings.UsesGaussianSplats(simulation);
    if (gaussian != g_GaussianActive || (gaussian && g_Settings.Seed != g_GaussianSeed))
    {
        // Drop the outgoing mode before lighting/reflections bind last frame's history.
        g_HistoryReady = false;
        g_PanoramaValid = false;
        g_SunVolumeComplete = false;
    }
    g_GaussianActive = gaussian;
    if (gaussian)
    {
        g_GaussianSeed = g_Settings.Seed;
        constants.Quality.w = 1;
        buffer.Gaussian = MakeGaussianConstants(g_GaussianSeconds, deltaTime, g_Settings.Seed);
    }
    FillTemporalConstants(constants, index, cloudWidth, cloudHeight, gaussian);
    buffer.Sun = PrepareSunVolume(constants);
    memcpy(g_Mapped + index * kConstantStride, &buffer, sizeof(buffer));
    DispatchSunVolume(commands, index, buffer.Medium, buffer.Sun);
    // 反射から見える雲の輪郭は、主に最も低い層の下側。層の底から厚さの 1/4 を代表高度にする。
    g_ReflectionCloudHeightValid = false;
    float lowestBottom = 0.0f;
    const UINT layerCount = (std::min)(constants.Quality.w, static_cast<UINT>(CloudSettings::MaxLayers));
    for (UINT layerIndex = 0; layerIndex < (std::max)(layerCount, 1u); ++layerIndex)
    {
        const XMFLOAT4& layer = layerIndex == 0 ? constants.Layer : constants.AdditionalLayers[layerIndex - 1].Layer;
        const bool enabled = layer.z > 0.0f && layer.w > 0.0f && layer.y > layer.x;
        if (!enabled || (g_ReflectionCloudHeightValid && layer.x >= lowestBottom))
        {
            continue;
        }
        lowestBottom = layer.x;
        g_ReflectionCloudHeight = layer.x + (layer.y - layer.x) * 0.25f;
        g_ReflectionCloudHeightValid = true;
    }
    g_ReflectionCloudHeightValid = g_ReflectionCloudHeightValid && cloudsEnabled;
}

D3D12_GPU_VIRTUAL_ADDRESS CloudRenderer::CopyFogResources(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE destination,
                                                          UINT frameIndex)
{
    const UINT increment = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    ID3D12Resource* baseVolume = g_SimulationBound ? SimulationVolume() : g_BaseNoise.Get();
    if (g_SimulationBound)
    {
        PinSimulationVolume();
    }
    for (UINT index = 0; index < 2; ++index)
    {
        ID3D12Resource* noise = index == 0 ? baseVolume : g_DetailNoise.Get();
        D3D12_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format = noise ? noise->GetDesc().Format : DXGI_FORMAT_R16_FLOAT;
        view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE3D;
        view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        view.Texture3D.MipLevels = 1;
        // シェーダー可視ヒープは記述子コピーのコピー元にできないため、SRV を直接作る。
        device->CreateShaderResourceView(noise, &view, destination);
        destination.ptr += increment;
    }
    return g_Constants ? g_Constants->GetGPUVirtualAddress() + (frameIndex % kFrames) * kConstantStride : 0;
}

bool CloudRenderer::TryGetWeatherCloudBase(float& height)
{
    if (!g_Available || !CloudsEnabled() || UsesSimulatedClouds() || g_Settings.Debug != CloudDebug::Normal ||
        !RenderQuality::HasProceduralWeather())
        return false;
    const auto& sample = RenderQuality::GetWeatherSample();
    const auto weather = CloudWeather::Resolve(sample.CloudCoverage, sample.RegionalWindX, sample.RegionalWindZ,
                                              Science::ScienceEngine::Atmosphere().MetersPerWorldUnit);
    const int count = g_Settings.UsesGaussianSplats(false) ? 1 : std::clamp(g_Settings.LayerCount, 1, CloudSettings::MaxLayers);
    bool found = false;
    for (int i = 0; i < count; ++i)
    {
        const auto layer = ResolveLayerForRendering(g_Settings.Layer(i));
        if (weather.Coverage(layer.z) <= 0 || layer.w <= 0 || layer.y <= layer.x || !std::isfinite(layer.x))
            continue;
        if (!found || layer.x < height)
        {
            found = true;
            height = layer.x;
        }
    }
    return found;
}

bool CloudRenderer::GetReflectionCloudHeight(float& height)
{
    height = g_ReflectionCloudHeight;
    return g_ReflectionCloudHeightValid;
}

void CloudRenderer::WriteReflectionPanoramaSrv(ID3D12Device* device, D3D12_CPU_DESCRIPTOR_HANDLE destination)
{
    if (!device)
    {
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC view{};
    view.Format = kPanoramaFormat;
    view.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    view.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    view.Texture2D.MipLevels = 1;
    // 無効なら null SRV（読むと 0 = 不透明度 0）にして、反射は空だけになる。
    ID3D12Resource* panorama = g_Available && g_PanoramaValid && CloudsEnabled() ? g_Panorama.Get() : nullptr;
    device->CreateShaderResourceView(panorama, &view, destination);
}

void CloudRenderer::BindLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex)
{
    if (!commands || !g_Heap)
    {
        return;
    }
    commands->SetGraphicsRootDescriptorTable(20, Gpu(ActiveBaseSrv()));
    commands->SetGraphicsRootDescriptorTable(21, Gpu(kDetailSrv));
    if (g_Constants)
    {
        commands->SetGraphicsRootConstantBufferView(22, g_Constants->GetGPUVirtualAddress() +
                                                            (frameIndex % kFrames) * kConstantStride);
    }
}

void CloudRenderer::BindForwardLighting(ID3D12GraphicsCommandList* commands, UINT frameIndex)
{
    if (!commands || !g_Heap || !g_Constants)
    {
        return;
    }
    commands->SetGraphicsRootDescriptorTable(24, Gpu(ActiveBaseSrv()));
    commands->SetGraphicsRootDescriptorTable(25, Gpu(kDetailSrv));
    commands->SetGraphicsRootConstantBufferView(27, g_Constants->GetGPUVirtualAddress() +
                                                        (frameIndex % kFrames) * kConstantStride);
}

void CloudRenderer::Render(ID3D12GraphicsCommandList* commands, UINT frameIndex, UINT width, UINT height,
                           D3D12_GPU_DESCRIPTOR_HANDLE depth, D3D12_GPU_DESCRIPTOR_HANDLE material,
                           D3D12_GPU_VIRTUAL_ADDRESS camera, D3D12_GPU_VIRTUAL_ADDRESS light,
                           D3D12_CPU_DESCRIPTOR_HANDLE sceneRtv, DXGI_FORMAT sceneFormat)
{
    g_RenderedValid = false;
    const bool panoramaHistory = g_PanoramaValid && !g_GaussianActive; // 前フレームのパノラマが今も使える値か
    g_PanoramaValid = false; // 下の描画で更新できたときだけ立て直す
    if (!IsActive() || !commands || !width || !height || !camera || !light || !g_RtvStart.ptr)
    {
        return;
    }
    if (sceneFormat != DXGI_FORMAT_R16G16B16A16_FLOAT && sceneFormat != DXGI_FORMAT_R8G8B8A8_UNORM)
    {
        return;
    }
    const UINT index = frameIndex % kFrames;
    const UINT cloudWidth = max(1u, static_cast<UINT>(ceilf(width * g_Settings.ResolutionScale)));
    const UINT cloudHeight = max(1u, static_cast<UINT>(ceilf(height * g_Settings.ResolutionScale)));
    if (!EnsureFrame(index, cloudWidth, cloudHeight))
    {
        return;
    }
    RenderProfiler::ScopedEvent total("Cloud Total", commands);
    auto& frame = g_Frames[index];
    commands->SetGraphicsRootSignature(g_DrawRoot.Get());
    commands->SetGraphicsRootDescriptorTable(11, Gpu(RendererState::g_kCLOUD_SUN_SRV));
    commands->SetGraphicsRootDescriptorTable(0, depth);
    commands->SetGraphicsRootDescriptorTable(1, Gpu(ActiveBaseSrv()));
    commands->SetGraphicsRootDescriptorTable(2, Gpu(kDetailSrv));
    commands->SetGraphicsRootDescriptorTable(3, Gpu(kFrameSrv + index * 2));
    commands->SetGraphicsRootDescriptorTable(4, Gpu(kFrameSrv + index * 2 + 1));
    commands->SetGraphicsRootDescriptorTable(5, material);
    commands->SetGraphicsRootConstantBufferView(6, camera);
    commands->SetGraphicsRootConstantBufferView(7, light);
    commands->SetGraphicsRootConstantBufferView(8, g_Constants->GetGPUVirtualAddress() + index * kConstantStride);
    const D3D12_GPU_DESCRIPTOR_HANDLE atmosphereLut = AtmosphereLut::GetGraphicsSrv();
    if (atmosphereLut.ptr)
    {
        commands->SetGraphicsRootDescriptorTable(10, atmosphereLut);
    }
    const auto skyAmbient = AtmosphereLut::GetCloudSkyAmbientSrv();
    commands->SetGraphicsRootDescriptorTable(
        12, skyAmbient.ptr ? skyAmbient : Gpu(RendererState::g_kCLOUD_SKY_AMBIENT_NULL_SRV));
    commands->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    {
        RenderProfiler::ScopedEvent profile(g_GaussianActive ? "Cloud Gaussian 4D" : "Cloud Raymarch", commands);
        const D3D12_RESOURCE_BARRIER toRenderTarget[2] = {
            CD3DX12_RESOURCE_BARRIER::Transition(frame.Color.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET),
            CD3DX12_RESOURCE_BARRIER::Transition(frame.Depth.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET)};
        commands->ResourceBarrier(_countof(toRenderTarget), toRenderTarget);
        const D3D12_CPU_DESCRIPTOR_HANDLE targets[] = {Rtv(index, 0), Rtv(index, 1)};
        commands->OMSetRenderTargets(2, targets, FALSE, nullptr);
        const CD3DX12_VIEWPORT viewport(0.0f, 0.0f, static_cast<float>(cloudWidth), static_cast<float>(cloudHeight));
        const CD3DX12_RECT scissor(0, 0, cloudWidth, cloudHeight);
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &scissor);
        commands->SetPipelineState(g_RaymarchPso.Get());
        commands->DrawInstanced(3, 1, 0, 0);
        const D3D12_RESOURCE_BARRIER toShaderRead[2] = {
            CD3DX12_RESOURCE_BARRIER::Transition(frame.Color.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead),
            CD3DX12_RESOURCE_BARRIER::Transition(frame.Depth.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead)};
        commands->ResourceBarrier(_countof(toShaderRead), toShaderRead);
    }
    {
        // 前フレームの蓄積結果へ再投影して混ぜる。履歴がないフレームは、使わないが有効な SRV を束ねる
        // （シェーダーは CloudTemporal.y = 0 で履歴を読まない）。
        RenderProfiler::ScopedEvent profile("Cloud Temporal Resolve", commands);
        const UINT historySource = g_UseHistory ? kHistorySrv + g_HistoryIndex : kFrameSrv + index * 2;
        commands->SetGraphicsRootDescriptorTable(9, Gpu(historySource));
        Transition(commands, frame.History.Get(), kRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
        const D3D12_CPU_DESCRIPTOR_HANDLE target = HistoryRtv(index);
        commands->OMSetRenderTargets(1, &target, FALSE, nullptr);
        commands->SetPipelineState(g_ResolvePso.Get());
        commands->DrawInstanced(3, 1, 0, 0);
        Transition(commands, frame.History.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kRead);
        // 合成は蓄積した結果を読む（t33）
        commands->SetGraphicsRootDescriptorTable(3, Gpu(kHistorySrv + index));
    }
    using PanoramaUpdate = CloudPanoramaHistory::Update;
    const bool needsPanorama = Raytracing::RadianceRequested();
    if (needsPanorama)
    {
        const auto panoramaUpdate = g_PanoramaPso
            ? CloudPanoramaHistory::Observe(g_PanoramaObservedSun, ObservePanoramaSun(), panoramaHistory,
                                           g_PanoramaNeedsClear, g_PanoramaFramesSinceUpdate, kPanoramaUpdateInterval)
            : PanoramaUpdate::Replace;
        if (panoramaUpdate == PanoramaUpdate::Reuse)
        {
            ++g_PanoramaFramesSinceUpdate;
            g_PanoramaValid = true;
        }
        else if (g_PanoramaPso && EnsurePanorama())
        {
            // 反射用の雲パノラマ。シーンの深度・雲の画面バッファは読まず、ルート引数 6～8・10 の定数と LUT だけを使う。
            // 合成の前に描き、合成が設定する出力先とビューポートを従来どおり最後に残す。
            RenderProfiler::ScopedEvent profile("Cloud Reflection Panorama", commands);
            Transition(commands, g_Panorama.Get(), kNoiseRead, D3D12_RESOURCE_STATE_RENDER_TARGET);
            const D3D12_CPU_DESCRIPTOR_HANDLE target = g_PanoramaRtvHeap->GetCPUDescriptorHandleForHeapStart();
            // 前の値が無い・古いときは混ぜずに上書きする
            const float blend = panoramaUpdate == PanoramaUpdate::Blend && !g_PanoramaNeedsClear ? kPanoramaBlend : 1.0f;
            if (g_PanoramaNeedsClear)
            {
                const float transparent[4] = {0.0f, 0.0f, 0.0f, 0.0f};
                commands->ClearRenderTargetView(target, transparent, 0, nullptr);
                g_PanoramaNeedsClear = false;
            }
            const float blendFactor[4] = {blend, blend, blend, blend};
            commands->OMSetBlendFactor(blendFactor);
            commands->OMSetRenderTargets(1, &target, FALSE, nullptr);
            const CD3DX12_VIEWPORT viewport(0.0f, 0.0f, static_cast<float>(kPanoramaSize), static_cast<float>(kPanoramaSize));
            const CD3DX12_RECT scissor(0, 0, kPanoramaSize, kPanoramaSize);
            commands->RSSetViewports(1, &viewport);
            commands->RSSetScissorRects(1, &scissor);
            commands->SetPipelineState(g_PanoramaPso.Get());
            commands->DrawInstanced(3, 1, 0, 0);
            const float defaultBlendFactor[4] = {1.0f, 1.0f, 1.0f, 1.0f};
            commands->OMSetBlendFactor(defaultBlendFactor);
            Transition(commands, g_Panorama.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, kNoiseRead);
            g_PanoramaValid = true;
            g_PanoramaFramesSinceUpdate = 0;
        }
    }
    {
        RenderProfiler::ScopedEvent profile("Cloud Composite", commands);
        commands->OMSetRenderTargets(1, &sceneRtv, FALSE, nullptr);
        const CD3DX12_VIEWPORT viewport(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));
        const CD3DX12_RECT scissor(0, 0, width, height);
        commands->RSSetViewports(1, &viewport);
        commands->RSSetScissorRects(1, &scissor);
        commands->SetPipelineState(sceneFormat == DXGI_FORMAT_R16G16B16A16_FLOAT ? g_CompositeHdrPso.Get()
                                                                                 : g_CompositeLdrPso.Get());
        commands->DrawInstanced(3, 1, 0, 0);
    }
    g_RenderedValid = true;
    g_RenderedIndex = index;
    g_LastCloudHistory = g_PreparedCloudHistory;
    g_HistoryReady = g_LastCloudHistory.Normal;
    g_HistoryIndex = index;
}

namespace
{
    // 雲ウィンドウ用のテクスチャ・マテリアルグラフ・フラクタル駆動ベースノイズ生成。
    // 生成はワーカースレッドで行い、結果は PrepareLighting でアップロードする。
    struct CustomNoiseJobResult
    {
        ProcStudio::Volume Volume;
        string Error;
        string Detail;
    };

    struct CustomNoiseJob
    {
        future<CustomNoiseJobResult> Result;
        string Label;
        bool Running = false;
    };

    CustomNoiseJob g_NoiseJob;
    string g_NoiseStatus;

    void StartNoiseJob(function<CustomNoiseJobResult()> work, string label)
    {
        g_NoiseJob.Result = async(launch::async, std::move(work));
        g_NoiseJob.Label = std::move(label);
        g_NoiseJob.Running = true;
        g_NoiseStatus = "生成中: " + g_NoiseJob.Label;
    }

    bool IsMaterialGraphCloudPath(const filesystem::path& path)
    {
        std::wstring lower = path.filename().wstring();
        for (wchar_t& ch : lower)
        {
            ch = static_cast<wchar_t>(std::towlower(ch));
        }
        const std::wstring materialSuffix = L".material";
        const std::wstring graphSuffix = L".graph.json";
        const bool isMaterial = lower.size() >= materialSuffix.size() &&
                                lower.compare(lower.size() - materialSuffix.size(), materialSuffix.size(),
                                              materialSuffix) == 0;
        const bool isGraph = lower.size() >= graphSuffix.size() &&
                             lower.compare(lower.size() - graphSuffix.size(), graphSuffix.size(), graphSuffix) == 0;
        return isMaterial || isGraph;
    }

    void StartMaterialGraphCloudJob(const filesystem::path& materialPath, int extent, float scale, int octaves,
                                    float verticalVariation, uint32_t seed,
                                    MaterialGraphBake::CloudVolumeChannel channel,
                                    MaterialGraphBake::CloudVolumeSampling sampling)
    {
        MaterialGraphBake::CloudVolumeRequest request;
        string displayName;
        string loadError;
        if (!MaterialGraphBake::LoadGraphForCloudVolume(materialPath, request.Graph, request.TexturePaths, displayName,
                                                        loadError))
        {
            g_NoiseStatus = "マテリアル読み込み失敗: " + loadError;
            return;
        }
        request.Extent = extent;
        request.Time = request.Graph.Settings.BakeTime;
        request.Scale = scale;
        request.Octaves = octaves;
        request.VerticalVariation = verticalVariation;
        request.Seed = seed;
        request.Channel = channel;
        request.Sampling = sampling;

        const string label = "マテリアルグラフ: " + displayName;
        StartNoiseJob(
            [request = std::move(request)]() mutable -> CustomNoiseJobResult {
                CustomNoiseJobResult jobResult;
                MaterialGraphBake::CloudVolumeResult generated = MaterialGraphBake::GenerateCloudVolume(request);
                if (!generated.Success)
                {
                    jobResult.Error = generated.Error;
                    return jobResult;
                }
                jobResult.Volume.Extent = generated.Extent;
                jobResult.Volume.Density = std::move(generated.Density);
                const char* modeText = "2D→3D変換";
                if (generated.EvaluatedIn3D)
                {
                    modeText = "3D直接評価";
                }
                jobResult.Detail = string(MaterialGraphBake::CloudVolumeChannelName(generated.ResolvedChannel)) +
                                   " / " + modeText;
                return jobResult;
            },
            label);
    }

    void DrawCustomNoiseUI()
    {
        static filesystem::path source;
        static filesystem::path materialSource;
        static int octaves = 3;
        static float variation = 1.0f;
        static int extent = 1; // 0 = 64, 1 = 128
        static int materialChannelIndex = static_cast<int>(MaterialGraphBake::CloudVolumeChannel::Auto);
        static int materialSamplingIndex = static_cast<int>(MaterialGraphBake::CloudVolumeSampling::Auto);
        static float materialScale = 1.0f;
        static ProcStudio::TextureParams fractal = [] {
            ProcStudio::TextureParams params;
            params.Kind = ProcStudio::TextureKind::FractalCloud;
            params.Noise.Frequency = 4;
            params.Coverage = 0.55f;
            params.Softness = 0.6f;
            return params;
        }();
        if (g_NoiseJob.Running && g_NoiseJob.Result.wait_for(chrono::seconds(0)) == future_status::ready)
        {
            g_NoiseJob.Running = false;
            const CustomNoiseJobResult jobResult = g_NoiseJob.Result.get();
            if (jobResult.Volume.Extent > 0)
            {
                CloudRenderer::SetCustomBaseNoise(jobResult.Volume.Density, jobResult.Volume.Extent, g_NoiseJob.Label);
                if (!jobResult.Detail.empty())
                {
                    g_NoiseStatus = "適用済み: " + g_NoiseJob.Label + " (" + jobResult.Detail + ")";
                }
                else
                {
                    g_NoiseStatus = "適用済み: " + g_NoiseJob.Label;
                }
            }
            else if (!jobResult.Error.empty())
            {
                g_NoiseStatus = "生成に失敗: " + jobResult.Error;
            }
            else
            {
                g_NoiseStatus = "生成に失敗しました: " + g_NoiseJob.Label;
            }
        }
        ImGui::TextWrapped("現在: %s", g_CustomActive ? g_CustomLabel.c_str() : "組み込みノイズ (Perlin-Worley)");
        if (!g_NoiseStatus.empty())
        {
            ImGui::TextDisabled("%s", g_NoiseStatus.c_str());
        }
        ImGui::Combo("生成解像度", &extent, "64^3 (高速)\000128^3\0");
        int size = 128;
        if (extent == 0)
        {
            size = 64;
        }
        ImGui::BeginDisabled(g_NoiseJob.Running);
        ImGui::SeparatorText("マテリアルグラフから生成");
        ImGui::TextWrapped("マテリアルノードグラフ (.material / .graph.json) から 3D 雲ベースノイズを生成します。"
                           "立体ノイズは 3D で直接評価し、2D ノードは周期 3D ボリュームへ変換します。");
        string dropButtonLabel = "マテリアル (.material) をここへドロップ";
        if (!materialSource.empty())
        {
            dropButtonLabel = ProceduralIO::ToUtf8(materialSource.filename());
        }
        ImGui::Button((dropButtonLabel + "##CloudMaterialDrop").c_str(),
                      ImVec2(ImGui::GetContentRegionAvail().x, 0.0f));
        ImGui::SetItemTooltip("アセットブラウザから .material をドラッグ＆ドロップすると、そのマテリアルグラフで雲を生成します。");
        if (ImGui::BeginDragDropTarget())
        {
            filesystem::path droppedPath;
            if (const ImGuiPayload* assetPayload = ImGui::AcceptDragDropPayload(AssetPayloadType))
            {
                if (assetPayload->Data != nullptr && assetPayload->DataSize == sizeof(AssetDragPayload))
                {
                    AssetDragPayload asset{};
                    memcpy(&asset, assetPayload->Data, sizeof(asset));
                    if (asset.Type == AssetType::Material)
                    {
                        droppedPath = MaterialManager::Registry().Resolve(asset.Handle);
                    }
                    else
                    {
                        g_NoiseStatus = "マテリアルアセット (.material) をドロップしてください";
                    }
                }
            }
            else if (const ImGuiPayload* pathPayload = ImGui::AcceptDragDropPayload("ASSET_PATH"))
            {
                if (pathPayload->Data != nullptr && pathPayload->DataSize > 0)
                {
                    const char* text = static_cast<const char*>(pathPayload->Data);
                    const size_t length = strnlen_s(text, static_cast<size_t>(pathPayload->DataSize));
                    const filesystem::path candidate = filesystem::u8path(string(text, length));
                    if (IsMaterialGraphCloudPath(candidate))
                    {
                        droppedPath = candidate;
                    }
                    else
                    {
                        g_NoiseStatus = ".material または .graph.json をドロップしてください";
                    }
                }
            }
            ImGui::EndDragDropTarget();
            if (!droppedPath.empty())
            {
                materialSource = droppedPath;
                const auto channel = static_cast<MaterialGraphBake::CloudVolumeChannel>(materialChannelIndex);
                const auto sampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(materialSamplingIndex);
                StartMaterialGraphCloudJob(materialSource, size, materialScale, octaves, variation, g_Settings.Seed,
                                           channel, sampling);
            }
        }
        const auto currentChannel = static_cast<MaterialGraphBake::CloudVolumeChannel>(materialChannelIndex);
        if (ImGui::BeginCombo("参照チャンネル##matcloud", MaterialGraphBake::CloudVolumeChannelName(currentChannel)))
        {
            constexpr int kChannelCount = static_cast<int>(MaterialGraphBake::CloudVolumeChannel::Count);
            for (int i = 0; i < kChannelCount; ++i)
            {
                const auto option = static_cast<MaterialGraphBake::CloudVolumeChannel>(i);
                const bool selected = (i == materialChannelIndex);
                if (ImGui::Selectable(MaterialGraphBake::CloudVolumeChannelName(option), selected))
                {
                    materialChannelIndex = i;
                }
                if (selected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        const auto currentSampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(materialSamplingIndex);
        if (ImGui::BeginCombo("評価方式##matcloud", MaterialGraphBake::CloudVolumeSamplingName(currentSampling)))
        {
            constexpr int kSamplingCount = static_cast<int>(MaterialGraphBake::CloudVolumeSampling::Count);
            for (int i = 0; i < kSamplingCount; ++i)
            {
                const auto option = static_cast<MaterialGraphBake::CloudVolumeSampling>(i);
                const bool selected = (i == materialSamplingIndex);
                if (ImGui::Selectable(MaterialGraphBake::CloudVolumeSamplingName(option), selected))
                {
                    materialSamplingIndex = i;
                }
                if (selected)
                {
                    ImGui::SetItemDefaultFocus();
                }
            }
            ImGui::EndCombo();
        }
        ImGui::DragFloat("評価スケール##matcloud", &materialScale, 0.05f, 0.1f, 16.0f, "%.2f",
                         ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::Button("マテリアルを指定して生成..."))
        {
            filesystem::path path;
            if (ProceduralIO::OpenFileDialog(
                    L"マテリアル / グラフ (*.material;*.graph.json)\0*.material;*.graph.json\0すべてのファイル\0*.*\0",
                    path))
            {
                materialSource = path;
                const auto channel = static_cast<MaterialGraphBake::CloudVolumeChannel>(materialChannelIndex);
                const auto sampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(materialSamplingIndex);
                StartMaterialGraphCloudJob(materialSource, size, materialScale, octaves, variation, g_Settings.Seed,
                                           channel, sampling);
            }
        }
        if (!materialSource.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("同じマテリアルで再生成"))
            {
                const auto channel = static_cast<MaterialGraphBake::CloudVolumeChannel>(materialChannelIndex);
                const auto sampling = static_cast<MaterialGraphBake::CloudVolumeSampling>(materialSamplingIndex);
                StartMaterialGraphCloudJob(materialSource, size, materialScale, octaves, variation, g_Settings.Seed,
                                           channel, sampling);
            }
        }
        ImGui::SeparatorText("テクスチャから生成");
        ImGui::TextWrapped("2D 画像はオクターブ重ねで 3D の周期ノイズに変換します。3D DDS はそのまま使用します。");
        ImGui::SliderInt("オクターブ", &octaves, 1, 6);
        ImGui::SliderFloat("高さ方向の変化", &variation, 0, 4);
        if (ImGui::Button("テクスチャを指定して生成..."))
        {
            filesystem::path path;
            if (ProceduralIO::OpenFileDialog(
                    L"画像 / ボリューム (*.png;*.jpg;*.dds;*.tga;*.bmp;*.hdr;*.tif)\0*.png;*.jpg;*.jpeg;*.dds;*.tga;*.bmp;*.hdr;*.tif;*.tiff\0すべてのファイル\0*.*\0",
                    path))
            {
                source = path;
                const int o = octaves;
                const float v = variation;
                const uint32_t seed = g_Settings.Seed;
                StartNoiseJob(
                    [path, o, v, size, seed]() -> CustomNoiseJobResult {
                        CustomNoiseJobResult jobResult;
                        string error;
                        if (ProceduralIO::LoadVolume(path, jobResult.Volume, error))
                        {
                            return jobResult;
                        }
                        ProcStudio::Image image;
                        if (!ProceduralIO::LoadImageFile(path, image, error))
                        {
                            jobResult.Error = error;
                            return jobResult;
                        }
                        jobResult.Volume = ProcStudio::VolumeFromImage(image, size, o, v, seed);
                        return jobResult;
                    },
                    ProceduralIO::ToUtf8(path.filename()));
            }
        }
        if (!source.empty())
        {
            ImGui::SameLine();
            if (ImGui::Button("同じテクスチャで再生成"))
            {
                const auto path = source;
                const int o = octaves;
                const float v = variation;
                const uint32_t seed = g_Settings.Seed;
                StartNoiseJob(
                    [path, o, v, size, seed]() -> CustomNoiseJobResult {
                        CustomNoiseJobResult jobResult;
                        string error;
                        if (ProceduralIO::LoadVolume(path, jobResult.Volume, error))
                        {
                            return jobResult;
                        }
                        ProcStudio::Image image;
                        if (!ProceduralIO::LoadImageFile(path, image, error))
                        {
                            jobResult.Error = error;
                            return jobResult;
                        }
                        jobResult.Volume = ProcStudio::VolumeFromImage(image, size, o, v, seed);
                        return jobResult;
                    },
                    ProceduralIO::ToUtf8(path.filename()));
            }
        }
        ImGui::SeparatorText("フラクタルノイズから生成");
        int basis = static_cast<int>(fractal.Noise.BasisType);
        if (ImGui::Combo("基底", &basis, "Perlin\0Value\0Worley\0Cell Edge\0"))
        {
            fractal.Noise.BasisType = static_cast<ProcStudio::Basis>(basis);
        }
        ImGui::InputScalar("Seed##fractal", ImGuiDataType_U32, &fractal.Noise.Seed);
        ImGui::SliderFloat("周波数", &fractal.Noise.Frequency, 1, 16, "%.0f");
        ImGui::SliderInt("オクターブ##fractal", &fractal.Noise.Octaves, 1, 8);
        ImGui::SliderFloat("Gain", &fractal.Noise.Gain, 0.2f, 0.8f);
        ImGui::SliderFloat("被覆率", &fractal.Coverage, 0, 1);
        ImGui::SliderFloat("柔らかさ", &fractal.Softness, 0.05f, 1);
        if (ImGui::Button("フラクタル雲ノイズを生成して適用"))
        {
            const auto params = fractal;
            StartNoiseJob(
                [params, size]() -> CustomNoiseJobResult {
                    CustomNoiseJobResult jobResult;
                    jobResult.Volume = ProcStudio::GenerateVolume(params, size);
                    return jobResult;
                },
                "フラクタル雲ノイズ");
        }
        ImGui::EndDisabled();
        ImGui::BeginDisabled(!g_CustomActive);
        if (ImGui::Button("組み込みノイズに戻す"))
        {
            CloudRenderer::ClearCustomBaseNoise();
            g_NoiseStatus.clear();
        }
        ImGui::EndDisabled();
        ImGui::TextDisabled("プロシージャルスタジオの「フラクタル雲」や、マテリアルグラフエディターからも適用できます。");
    }
} // 名前空間

namespace
{
    void DrawCondensationControls(CloudLayerSettings::CondensationSettings& settings)
    {
        ImGui::DragFloat("強制上昇の高さ", &settings.AvailableLiftMeters, 5.0f, 0, 6000, "%.0f m",
                         ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("地形や前線で空気が押し上げられる高さ。途中で自由対流高度に達すると、"
                              "浮力で平衡高度まで昇ります。");
        const auto result = ResolveCondensation(settings);
        if (!result.Parcel.LiftingCondensationLevel)
        {
            ImGui::TextWrapped("雲なし。地表の空気は、液滴モデルの温度範囲内で飽和に達しません。");
        }
        else
        {
            ImGui::Text("雲底 Y %.1f（持ち上げ凝結高度 %.0f m）", result.BottomHeight,
                        *result.Parcel.LiftingCondensationLevel);
            if (result.FormsCloud())
            {
                ImGui::Text("雲頂 Y %.1f（%s %.0f m）", result.TopHeight,
                            result.FreeConvection ? "平衡高度" : "強制上昇", result.TopMeters);
            }
            else
            {
                ImGui::TextWrapped("雲なし。凝結高度まで持ち上がりません。");
            }
        }
        ImGui::TextDisabled("地表の気温・湿度・気圧は「科学設定」の大気で変更します。");
    }

    void DrawSimulationControls()
    {
        auto& model = Science::ScienceEngine::CloudModel();
        if (!model.Enabled)
        {
            ImGui::TextWrapped("雲解像モデルが停止しています。");
            if (ImGui::Button("モデルを開始"))
            {
                model.Enabled = true;
            }
        }
        const auto diagnostics = Science::ScienceEngine::Clouds().Diagnostics();
        const int minutes = static_cast<int>(diagnostics.SimulatedSeconds / 60.0);
        ImGui::Text("物理時間 %d:%02d", minutes / 60, minutes % 60);
        if (diagnostics.SpinningUp)
        {
            ImGui::SameLine();
            ImGui::TextDisabled("（スピンアップ中、残り %.0f 分）", diagnostics.PendingSeconds / 60.0);
        }
        if (diagnostics.CloudTopMeters > diagnostics.CloudBottomMeters)
        {
            ImGui::Text("雲底 %.0f m / 雲頂 %.0f m（地表から）", diagnostics.CloudBottomMeters,
                        diagnostics.CloudTopMeters);
            ImGui::Text("雲量 %.0f %% | 雲粒の有効直径 %.1f µm", diagnostics.CloudCoverFraction * 100.0,
                        diagnostics.EffectiveDiameterMicrometers);
            const double domainHeight = model.DomainHeightMeters();
            if (diagnostics.CloudTopMeters >= domainHeight - 1.0)
            {
                ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                                   "雲頂が計算領域の上端に達しています。科学設定で領域を広げてください。");
            }
        }
        else
        {
            ImGui::TextDisabled("雲はまだできていません。");
        }

        ImGui::SeparatorText("描画範囲");
        ImGui::Checkbox("計算領域を水平に敷き詰める", &g_Settings.TileSimulation);
        ImGui::SetItemTooltip("計算領域は水平方向に周期境界なので、敷き詰めても継ぎ目はできません。"
                              "オフにすると領域の外は晴れになります。");
        ImGui::BeginDisabled(!g_Settings.TileSimulation);
        ImGui::SliderFloat("繰り返しのずらし", &g_Settings.TileWarpStrength, 0, 1, "%.2f");
        ImGui::SetItemTooltip("同じ計算領域が並んで見えるのを崩すため、場所ごとに読み出す位置を水平にずらします。\n"
                              "値は計算領域の幅に対する割合です。大きいほど繰り返しが分かりにくくなる一方、"
                              "雲が横に引き伸ばされます。0 で無効。");
        ImGui::SliderFloat("ずらしの周期", &g_Settings.TileWarpPeriod, 0.5f, 20, "領域 × %.2f",
                           ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("ずらしの模様の大きさ（計算領域の幅の何倍か）。短いほど雲がゆがみます。\n"
                              "整数にすると模様も領域ごとに繰り返すので、3.7 のような半端な値にします。");
        ImGui::EndDisabled();
        ImGui::DragFloat("最大描画距離", &g_Settings.MaxTraceDistance, 10, 0.1f, 100000, "%.0f");
        ImGui::SliderFloat("描画解像度", &g_Settings.ResolutionScale, 0.25f, 1);

        ImGui::SeparatorText("格子の補間");
        int filter = static_cast<int>(g_Settings.SimulationFilter);
        ImGui::RadioButton("線形（8 セル）", &filter, 0);
        ImGui::SameLine();
        ImGui::RadioButton("3 次 B スプライン（64 セル）", &filter, 1);
        g_Settings.SimulationFilter = static_cast<CloudSimulationFilter>(filter);
        ImGui::SetItemTooltip("線形補間は格子の面が角ばって見えます。3 次は滑らかですが、"
                              "1〜2 セルの小さな雲は薄くなり、読み出しが 8 倍になります。\n"
                              "角ばりの根本対策は「科学設定」で水平セル数を増やすことです。");

        ImGui::SeparatorText("格子より細かい輪郭（もくもく感）");
        ImGui::TextWrapped("格子（%.0f m）では積雲の縁のこぶと鋭い輪郭を解像できないため、"
                           "雲の縁をノイズのこぶで削り、くっきりした輪郭に作り直します。",
                           model.CellMeters());
        ImGui::SliderFloat("こぶの大きさ", &g_Settings.SimulationBillowMeters, 5, 5000, "%.0f m",
                           ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("最も大きなこぶの大きさ。格子の 1〜2 倍が目安です。小さなこぶはこの約 1/3 で重なります。");
        ImGui::SliderFloat("こぶの間を削る強さ", &g_Settings.SimulationErosion, 0, 1, "%.2f");
        ImGui::SetItemTooltip("0 で格子の補間のまま（ぼんやりした従来の見た目）。大きいほどカリフラワー状になります。");
        ImGui::SliderFloat("輪郭のぼけ幅", &g_Settings.SimulationEdgeSoftness, 0.02f, 1, "%.2f",
                           ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("小さいほど縁がくっきりします。霧や層雲のような柔らかい雲は大きめにします。");
        ImGui::SliderFloat("輪郭とみなす消散係数", &g_Settings.DetailEdgeExtinction, 0.001f, 1, "%.3f /m",
                           ImGuiSliderFlags_Logarithmic);
        ImGui::SetItemTooltip("消散係数がこの値より小さい所を雲の縁とみなし、こぶで作り直してこの濃さで埋めます。\n"
                              "大きくすると雲の内部まで崩れ、小さくすると縁だけが変わります。");

        ImGui::SeparatorText("光学");
        ImGui::TextWrapped("消散係数は雲水量と雲粒の数濃度から、位相関数は雲粒の直径から求めます（Mie 散乱の近似）。");
        ImGui::SliderFloat("空からの散乱光", &g_Settings.AmbientStrength, 0, 10);
        ImGui::SetItemTooltip("空と地表の照り返しから雲が受ける光の倍率です。1 で画面の空（大気）の明るさそのまま。");
        ImGui::SliderFloat("上の雲による空の光の遮り", &g_Settings.SimulationSkyOcclusion, 0, 4, "%.2f");
        ImGui::SetItemTooltip("真上にある雲が空の光を遮る強さ。雲底や塔の間の谷間が暗くなり、立体感が出ます。0 で無効。");
        ImGui::SliderFloat("パウダー効果", &g_Settings.PowderStrength, 0, 2, "%.2f");
        ImGui::SetItemTooltip("光の入口（太陽側の薄い縁）で多重散乱をさらに弱め、縁の陰影を強めます。\n"
                              "0 で物理的な近似どおり。1 より大きい値は 1 と同じです。");
        ImGui::TextDisabled("大気・風・地表のフラックスは「科学設定」で変更します。");
    }
}

void CloudRenderer::DrawDebugUI()
{
    ImGui::Checkbox("Enable clouds", &g_Settings.Enabled);
    ImGui::Checkbox("Cloud shadows", &g_Settings.CastShadows);
    ImGui::SliderFloat("太陽光の減衰倍率", &g_Settings.SunOpticalDepthScale, 0.25f, 4, "%.2f");
    ImGui::SetItemTooltip("太陽方向の光学的厚さに掛ける倍率です。1 で雲の消散係数をそのまま使います。\n"
                          "雲の裏側や地表に直射光が届きすぎる場合は、少しずつ上げてください。");
    ImGui::SliderFloat("雲の多重散乱", &g_Settings.MultipleScattering, 0, 0.85f, "%.2f");
    ImGui::SetItemTooltip("雲の中で何度も散乱して回り込む光の強さです。0.4 で物理的な近似どおり、0 で単一散乱のみ。\n"
                          "厚い雲の陰を深くするには下げます。");
    ImGui::Checkbox("雲間の光芒を地表の雲影と連動", &g_Settings.ShaftsFollowShadows);
    ImGui::SetItemTooltip("オフにすると、地表の雲影を切っても太陽光が雲の隙間から霧に差し込みます。");
    ImGui::BeginDisabled(g_Settings.ShaftsFollowShadows && !g_Settings.CastShadows);
    ImGui::SliderFloat("雲間の光芒のコントラスト", &g_Settings.ShaftContrast, 0, 4, "%.2f");
    ImGui::SetItemTooltip("大気・フォグの太陽光だけに作用します。0 で雲の遮光なし、1 で通常の透過率、"
                          "1 より大きいと雲の下を暗くして光の筋を際立たせます。");
    ImGui::SliderInt("光芒のステップ数", &g_Settings.ShaftSteps, 16, 192);
    ImGui::SetItemTooltip("雲の手前で光の筋に段差が見える場合は増やします。フロクセルでは奥行き分割数に応じてセル内を細分します。");
    ImGui::EndDisabled();
    if (!g_Available)
    {
        ImGui::TextUnformatted("Cloud pipelines unavailable");
    }
    int source = static_cast<int>(g_Settings.ShapeSource);
    bool sourceChanged = ImGui::RadioButton("プロシージャル（ノイズ）", &source, 0);
    ImGui::SameLine();
    sourceChanged |= ImGui::RadioButton("物理シミュレーション", &source, 1);
    if (sourceChanged)
    {
        g_Settings.ShapeSource = static_cast<CloudShapeSource>(source);
        if (g_Settings.ShapeSource == CloudShapeSource::Simulation)
        {
            Science::ScienceEngine::CloudModel().Enabled = true;
        }
    }
    const bool simulation = g_Settings.ShapeSource == CloudShapeSource::Simulation;
    const bool simulationSelected = simulation || UsesSimulatedClouds();
    int renderMode = static_cast<int>(simulationSelected ? CloudRenderMode::Raymarch : g_Settings.RenderMode);
    ImGui::BeginDisabled(simulationSelected);
    if (ImGui::Combo("雲の描画モード", &renderMode, "レイマーチング\0" "4D ガウシアンスプラット（実験版）\0"))
    {
        g_Settings.RenderMode = static_cast<CloudRenderMode>(renderMode);
    }
    ImGui::EndDisabled();
    const bool gaussianMode = g_Settings.UsesGaussianSplats(simulationSelected);
    if (simulationSelected)
    {
        ImGui::TextWrapped("物理シミュレーションの雲はレイマーチングで描画します。4D モードはノイズ雲用です。");
        if (Science::ScienceEngine::HasSceneSettings() && Science::ScienceEngine::CloudModel().Enabled)
        {
            ImGui::TextWrapped("シーンの雲解像モデルが優先されています。切替は NaturalScience の Inspector でモデルをオフにしてから。");
        }
    }
    else if (gaussianMode)
    {
        ImGui::TextWrapped("ワールド原点を中心とする幅 1600 の範囲に、第 1 層の雲を描きます。"
                           "「Layer 1」で雲の高さ・被覆率・密度とノイズを調整できます。");
        ImGui::TextWrapped("雲と一緒に動く 3D ノイズを計算して濃淡と輪郭を作ります。"
                           "追加レイヤーとカスタムノイズテクスチャは使いません。");
    }
    if (simulation)
    {
        DrawSimulationControls();
    }
    if (!simulation && ImGui::TreeNodeEx("Layers", ImGuiTreeNodeFlags_DefaultOpen))
    {
        int removeIndex = -1;
        for (int index = 0; index < g_Settings.LayerCount; ++index)
        {
            auto& layer = g_Settings.Layer(index);
            ImGui::PushID(index);
            if (ImGui::TreeNodeEx("Layer", ImGuiTreeNodeFlags_DefaultOpen, "Layer %d", index + 1))
            {
                ImGui::Checkbox("Enabled", &layer.LayerEnabled);
                ImGui::Checkbox("凝結条件から雲を生成", &layer.Condensation.Enabled);
                if (layer.Condensation.Enabled)
                {
                    DrawCondensationControls(layer.Condensation);
                }
                else
                {
                    ImGui::DragFloat("Bottom Height", &layer.BottomHeight, 0.5f);
                    ImGui::DragFloat("Top Height", &layer.TopHeight, 0.5f);
                }
                ImGui::SliderFloat("Coverage", &layer.Coverage, 0, 1);
                ImGui::SliderFloat("Density", &layer.Density, 0, 10);
                const bool gaussianLayer = gaussianMode && index == 0;
                ImGui::DragFloat(gaussianLayer ? "大きな模様の細かさ" : "Base Scale", &layer.BaseScale, 0.0001f, 0.00001f, 1, "%.5f");
                ImGui::DragFloat(gaussianLayer ? "細部の細かさ" : "Detail Scale", &layer.DetailScale, 0.0001f, 0.00001f, 4, "%.5f");
                ImGui::SliderFloat(gaussianLayer ? "ノイズの強さ" : "Detail Strength", &layer.DetailStrength, 0, 1);
                if (gaussianLayer)
                {
                    ImGui::TextWrapped("強さ 0 はガウシアンのみ。値を上げると雲の縁や内側に模様が現れます。");
                }
                ImGui::BeginDisabled(g_Settings.LayerCount <= 1);
                if (ImGui::Button("Remove layer"))
                {
                    removeIndex = index;
                }
                ImGui::EndDisabled();
                ImGui::TreePop();
            }
            ImGui::PopID();
        }
        if (removeIndex >= 0)
        {
            g_Settings.RemoveLayer(removeIndex);
        }
        ImGui::BeginDisabled(g_Settings.LayerCount >= CloudSettings::MaxLayers);
        if (ImGui::Button("Add layer"))
        {
            g_Settings.AddLayer();
        }
        ImGui::EndDisabled();
        ImGui::TextWrapped("凝結モードでは、ワールド共通の大気から雲底と雲頂を求めます。被覆率と密度は見た目を調整します。");
        ImGui::TreePop();
    }
    if (!simulation && ImGui::TreeNode("Wind"))
    {
        ImGui::SliderFloat("Direction X", &g_Settings.WindX, -1, 1);
        ImGui::SliderFloat("Direction Z", &g_Settings.WindZ, -1, 1);
        ImGui::DragFloat("Speed", &g_Settings.WindSpeed, 0.1f, 0, 1000);
        ImGui::TreePop();
    }
    if (!simulation && ImGui::TreeNode("Lighting"))
    {
        ImGui::DragFloat("Extinction", &g_Settings.Extinction, 0.001f, 0, 10, "%.4f");
        ImGui::SliderFloat("Phase G", &g_Settings.PhaseG, -0.9f, 0.9f);
        ImGui::SliderFloat("Ambient Strength", &g_Settings.AmbientStrength, 0, 10);
        ImGui::SetItemTooltip("1 = sky radiance from the atmosphere LUT");
        ImGui::SliderFloat("Powder Strength", &g_Settings.PowderStrength, 0, 2);
        ImGui::SetItemTooltip("Extra darkening of multiple scattering at the sunlit entry edge (0 = physical). Values above 1 act as 1.");
        ImGui::TreePop();
    }
    if (ImGui::TreeNode("Quality"))
    {
        if (ImGui::Button("Low"))
        {
            g_Settings.ApplyQuality(CloudQuality::Low);
        }
        ImGui::SameLine();
        if (ImGui::Button("Medium"))
        {
            g_Settings.ApplyQuality(CloudQuality::Medium);
        }
        ImGui::SameLine();
        if (ImGui::Button("High"))
        {
            g_Settings.ApplyQuality(CloudQuality::High);
        }
        ImGui::SameLine();
        if (ImGui::Button("Ultra"))
        {
            g_Settings.ApplyQuality(CloudQuality::Ultra);
        }
        ImGui::SetItemTooltip("高負荷。雲を画面の 75% の幅と高さで描き、光芒を 128 ステップで積分します。");
        ImGui::SliderInt("View Steps", &g_Settings.ViewSteps, 1, 256);
        ImGui::SliderInt("Light Steps", &g_Settings.LightSteps, 1, 32);
        ImGui::SetItemTooltip("月光や、太陽の遮光マップの範囲外で使う光線のサンプル数です。");
        ImGui::SliderInt("雲影の解像度", &g_Settings.ShadowResolution, 128, CloudSettings::MaxShadowResolution);
        ImGui::SetItemTooltip("太陽方向から雲を見る格子の一辺です。細い光の筋や雲影の輪郭を細かくします。");
        ImGui::SliderInt("雲影の高度分割数", &g_Settings.ShadowSlices, 8, CloudSettings::MaxShadowSlices);
        ImGui::SetItemTooltip("雲頂から雲底までの消散を積分する回数です。薄い雲の見落としや雲内の段差を抑えます。");
        ImGui::DragFloat("Max Trace Distance", &g_Settings.MaxTraceDistance, 10, 0.1f, 100000);
        ImGui::SliderFloat("Resolution Scale", &g_Settings.ResolutionScale, 0.25f, 1);
        ImGui::SliderFloat("Jitter Strength", &g_Settings.JitterStrength, 0, 1);
        ImGui::Checkbox("Temporal Accumulation", &g_Settings.TemporalAccumulation);
        ImGui::TreePop();
    }
    if (!simulation && ImGui::TreeNode("Noise"))
    {
        ImGui::InputScalar("Seed", ImGuiDataType_U32, &g_Settings.Seed);
        if (ImGui::Button("Regenerate"))
        {
            GenerateNoise(g_Settings.Seed);
        }
        ImGui::SliderFloat("Noise Slice", &g_Settings.NoiseSlice, 0, 1);
        ImGui::Text("Generations: %u", g_GenerationCount);
        ImGui::TreePop();
    }
    if (!simulation && ImGui::TreeNodeEx("ノイズテクスチャ (形状ノイズの差し替え)", ImGuiTreeNodeFlags_DefaultOpen))
    {
        DrawCustomNoiseUI();
        ImGui::TreePop();
    }
    int debug = static_cast<int>(g_Settings.Debug);
    if (ImGui::Combo(
            "Debug View", &debug,
            "Normal\0Density\0Transmittance\0Lighting\0Cloud Depth\0Step Count\0Base Noise Slice\0Detail Noise Slice\0"))
    {
        g_Settings.Debug = static_cast<CloudDebug>(debug);
    }
    int preset = -1;
    if (!simulation && ImGui::Combo("Layer 1 preset", &preset, "Clear\0Fair\0Cloudy\0Overcast\0Storm\0"))
    {
        g_Settings.ApplyPreset(static_cast<CloudPreset>(preset));
    }
    const auto& timing = RenderProfiler::GetLatest();
    if (!timing.GpuTimingValid)
    {
        ImGui::TextUnformatted("GPU timing pending");
    }
    else
    {
        for (const auto& pass : timing.Passes)
        {
            if (pass.Name == "Cloud Sun Optical Depth" || pass.Name == "Cloud Raymarch" ||
                pass.Name == "Cloud Gaussian 4D" || pass.Name == "Cloud Composite" || pass.Name == "Cloud Total")
            {
                ImGui::Text("%s: %.3f ms", pass.Name.c_str(), pass.GpuMs);
            }
        }
    }
    g_Settings.Validate();
}

