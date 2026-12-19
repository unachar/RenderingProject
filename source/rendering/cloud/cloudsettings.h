#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>

enum class CloudQuality
{
    Low,
    Medium,
    High,
    Ultra
};
// Persisted values: configurations written before this setting use raymarching.
enum class CloudRenderMode
{
    Raymarch = 0,
    GaussianSplat4D = 1
};
enum class CloudPreset
{
    Clear,
    Fair,
    Cloudy,
    Overcast,
    Storm
};
// 雲の形をどこから作るか。
//  Procedural : ノイズで形を作り、高さ・被覆率・密度を手で決める（従来の方式）
//  Simulation : 科学エンジンの雲解像モデル（ScienceEngine::Clouds）の雲水量から形と光学特性を作る
enum class CloudShapeSource
{
    Procedural,
    Simulation
};
// 雲解像モデルの格子をどう補間して読むか。
//  Trilinear : 隣接 8 セルの線形補間（格子の面が角ばって見えやすい）
//  Tricubic  : 3 次 B スプライン（線形補間 8 回で 64 セルを読む。滑らかだが、ごく小さな雲は薄くなる）
enum class CloudSimulationFilter
{
    Trilinear,
    Tricubic
};
enum class CloudDebug
{
    Normal,
    Density,
    Transmittance,
    Lighting,
    Depth,
    Steps,
    BaseNoise,
    DetailNoise
};

// 継承した第1層により、既存の設定と検証 API を維持する。
struct CloudLayerSettings
{
    // 地表の空気塊の状態（気温・湿度・気圧）はワールド共通の大気設定（Science::AtmosphereSettings）を使う。
    // レイヤーごとに持つのは、地形や前線で強制的に持ち上げられる高さだけ。
    struct CondensationSettings
    {
        bool Enabled = false;
        float AvailableLiftMeters = 650.0f;
    };

    bool LayerEnabled = true;
    float BottomHeight = 20.0f;
    float TopHeight = 40.0f;
    float Coverage = 0.55f;
    float Density = 1.0f;
    float BaseScale = 0.006f;
    float DetailScale = 0.04f;
    float DetailStrength = 0.18f;
    CondensationSettings Condensation;

    void ValidateLayer()
    {
        auto bounded = [](float value, float fallback, float low, float high) {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        };
        BottomHeight = bounded(BottomHeight, 20, -10000, 10000);
        TopHeight = bounded(TopHeight, 40, BottomHeight + 0.01f, 20000);
        Coverage = bounded(Coverage, 0.55f, 0, 1);
        Density = bounded(Density, 1, 0, 10);
        BaseScale = bounded(BaseScale, 0.006f, 0.00001f, 1);
        DetailScale = bounded(DetailScale, 0.04f, 0.00001f, 4);
        DetailStrength = bounded(DetailStrength, 0.18f, 0, 1);
        Condensation.AvailableLiftMeters = bounded(Condensation.AvailableLiftMeters, 650, 0, 6000);
    }
};

struct CloudSettings : CloudLayerSettings
{
    static constexpr int MaxLayers = 4;
    int LayerCount = 1;
    CloudLayerSettings AdditionalLayers[MaxLayers - 1];
    bool Enabled = false;
    bool CastShadows = true;
    // 旧設定では地表の雲影と雲間の光芒を一緒に切り替えていた。
    bool ShaftsFollowShadows = true;
    float ShaftContrast = 1.0f;
    static constexpr int MaxShadowResolution = 512;
    static constexpr int MaxShadowSlices = 48;
    int ShadowResolution = 256;
    int ShadowSlices = 24;
    int ShaftSteps = 64;
    float SunOpticalDepthScale = 1.0f;
    float MultipleScattering = 0.4f;
    CloudRenderMode RenderMode = CloudRenderMode::Raymarch;
    CloudShapeSource ShapeSource = CloudShapeSource::Procedural;
    // シミュレーションの計算領域（水平は周期境界）を水平方向に敷き詰めて描くか。false なら領域の外は晴れ。
    bool TileSimulation = true;
    CloudSimulationFilter SimulationFilter = CloudSimulationFilter::Tricubic;
    // 敷き詰めた計算領域の繰り返しを崩す水平のずらし。振幅は領域幅に対する割合、周期は領域幅の何倍か。
    // 周期を整数にすると、ずらしの模様も領域にそろって繰り返すので、半端な値にする。
    float TileWarpStrength = 0.25f;
    float TileWarpPeriod = 3.7f;
    // 格子より細かい輪郭を作り直す範囲。消散係数 [1/m] がこれより小さい雲の縁を、もくもくした輪郭に置き換える。
    float DetailEdgeExtinction = 0.05f;
    // ---- 雲解像モデルの格子より細かい輪郭（カリフラワー状のこぶ）。長さは実際のメートル。
    // 格子の大きさ（50–200 m）では、積雲の縁の細かなこぶと鋭い輪郭は解像できないので、描画で補う。
    float SimulationBillowMeters = 150.0f;  // 最も大きなこぶの大きさ。格子の 1–2 倍が目安
    float SimulationErosion = 0.65f;        // こぶの間を削る強さ。0 で格子の補間のまま（従来の見た目）
    float SimulationEdgeSoftness = 0.15f;   // 輪郭のぼけ幅（輪郭の範囲に対する割合）。小さいほど縁がくっきりする
    // 雲の上にある雲で空の光が遮られる強さ。雲底や雲の谷間が暗くなり、立体感が出る。0 で無効。
    float SimulationSkyOcclusion = 1.0f;
    float Extinction = 0.12f;
    float PhaseG = 0.65f;
    float AmbientStrength = 1.0f; // 空と地表からの光の倍率。1 で大気 LUT の空の明るさそのまま
    float PowderStrength = 0.0f;
    float JitterStrength = 1.0f;
    // 時間方向の蓄積：フレームごとにレイをずらして前フレームと混ぜ、縞・段差・遠景のちらつきを消す。
    // 無効にすると従来どおり 1 フレームで完結する（毎フレーム同じ結果になる）。
    bool TemporalAccumulation = true;
    float WindX = 1.0f;
    float WindZ = 0.25f;
    float WindSpeed = 1.0f;
    float MaxTraceDistance = 2000.0f;
    float ResolutionScale = 0.5f;
    float NoiseSlice = 0.5f;
    int ViewSteps = 64;
    int LightSteps = 6;
    uint32_t Seed = 1337;
    CloudDebug Debug = CloudDebug::Normal;

    bool UsesGaussianSplats(bool simulation) const
    {
        return !simulation && ShapeSource == CloudShapeSource::Procedural && RenderMode == CloudRenderMode::GaussianSplat4D;
    }

    float EffectiveShaftContrast() const
    {
        return ShaftsFollowShadows && !CastShadows ? 0.0f : ShaftContrast;
    }

    CloudLayerSettings& Layer(int index)
    {
        if (index == 0)
        {
            return *this;
        }
        return AdditionalLayers[index - 1];
    }

    bool AddLayer()
    {
        if (LayerCount >= MaxLayers)
        {
            return false;
        }
        const float previousTop = Layer(LayerCount - 1).TopHeight;
        auto& layer = Layer(LayerCount);
        layer = CloudLayerSettings{};
        layer.BottomHeight = previousTop + 10.0f;
        layer.TopHeight = layer.BottomHeight + 10.0f;
        ++LayerCount;
        Validate();
        return true;
    }

    bool RemoveLayer(int index)
    {
        if (LayerCount <= 1 || index < 0 || index >= LayerCount)
        {
            return false;
        }
        for (int next = index + 1; next < LayerCount; ++next)
        {
            Layer(next - 1) = Layer(next);
        }
        --LayerCount;
        Layer(LayerCount) = CloudLayerSettings{};
        return true;
    }

    void ApplyQuality(CloudQuality quality)
    {
        switch (quality)
        {
            case CloudQuality::Low:
                ViewSteps = 40;
                LightSteps = 4;
                ShadowResolution = 192;
                ShadowSlices = 16;
                ShaftSteps = 32;
                break;
            case CloudQuality::Medium:
                ViewSteps = 64;
                LightSteps = 6;
                ShadowResolution = 256;
                ShadowSlices = 24;
                ShaftSteps = 64;
                break;
            case CloudQuality::Ultra:
                ViewSteps = 144;
                LightSteps = 16;
                ShadowResolution = MaxShadowResolution;
                ShadowSlices = MaxShadowSlices;
                ShaftSteps = 128;
                ResolutionScale = 0.75f;
                return;
            default:
                ViewSteps = 96;
                LightSteps = 10;
                ShadowResolution = 384;
                ShadowSlices = 32;
                ShaftSteps = 96;
                break;
        }
        ResolutionScale = 0.5f;
    }

    void ApplyPreset(CloudPreset preset)
    {
        constexpr float coverage[] = {0.0f, 0.35f, 0.6f, 0.95f, 1.0f};
        constexpr float density[] = {1.0f, 0.7f, 1.0f, 1.4f, 2.0f};
        const int index = std::clamp(static_cast<int>(preset), 0, 4);
        Coverage = coverage[index];
        Density = density[index];
    }

    void Validate()
    {
        auto bounded = [](float value, float fallback, float low, float high) {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        };
        ShaftContrast = bounded(ShaftContrast, 1.0f, 0, 4);
        ShadowResolution = std::clamp(ShadowResolution, 128, MaxShadowResolution);
        ShadowSlices = std::clamp(ShadowSlices, 8, MaxShadowSlices);
        ShaftSteps = std::clamp(ShaftSteps, 16, 192);
        SunOpticalDepthScale = bounded(SunOpticalDepthScale, 1.0f, 0.25f, 4);
        MultipleScattering = bounded(MultipleScattering, 0.4f, 0, 0.85f);
        LayerCount = std::clamp(LayerCount, 1, MaxLayers);
        ValidateLayer();
        for (auto& layer : AdditionalLayers)
        {
            layer.ValidateLayer();
        }
        if (RenderMode != CloudRenderMode::GaussianSplat4D)
        {
            RenderMode = CloudRenderMode::Raymarch;
        }
        ShapeSource = static_cast<CloudShapeSource>(std::clamp(static_cast<int>(ShapeSource), 0, 1));
        SimulationFilter = static_cast<CloudSimulationFilter>(std::clamp(static_cast<int>(SimulationFilter), 0, 1));
        TileWarpStrength = bounded(TileWarpStrength, 0.25f, 0, 1);
        TileWarpPeriod = bounded(TileWarpPeriod, 3.7f, 0.5f, 20);
        DetailEdgeExtinction = bounded(DetailEdgeExtinction, 0.05f, 0.001f, 1);
        SimulationBillowMeters = bounded(SimulationBillowMeters, 150.0f, 5.0f, 5000.0f);
        SimulationErosion = bounded(SimulationErosion, 0.65f, 0, 1);
        SimulationEdgeSoftness = bounded(SimulationEdgeSoftness, 0.15f, 0.02f, 1);
        SimulationSkyOcclusion = bounded(SimulationSkyOcclusion, 1.0f, 0, 4);
        Extinction = bounded(Extinction, 0.12f, 0, 10);
        PhaseG = bounded(PhaseG, 0.65f, -0.9f, 0.9f);
        AmbientStrength = bounded(AmbientStrength, 1.0f, 0, 10);
        PowderStrength = bounded(PowderStrength, 0, 0, 2);
        JitterStrength = bounded(JitterStrength, 1, 0, 1);
        WindX = bounded(WindX, 1, -1, 1);
        WindZ = bounded(WindZ, 0.25f, -1, 1);
        WindSpeed = bounded(WindSpeed, 1, 0, 1000);
        MaxTraceDistance = bounded(MaxTraceDistance, 2000, 0.1f, 100000);
        ResolutionScale = bounded(ResolutionScale, 0.5f, 0.25f, 1);
        NoiseSlice = bounded(NoiseSlice, 0.5f, 0, 1);
        ViewSteps = std::clamp(ViewSteps, 1, 256);
        LightSteps = std::clamp(LightSteps, 1, 32);
        Debug = static_cast<CloudDebug>(std::clamp(static_cast<int>(Debug), 0, 7));
    }
};
