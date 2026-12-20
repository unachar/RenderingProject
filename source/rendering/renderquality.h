#pragma once
// =============================================================================================
// 描画品質設定（RenderQuality）
//   画質向上機能の設定をまとめたヘッダー（ヘッダーのみ。.vcxproj への追加不要）。
//   ・IBL DFG LUT / 多重散乱 GGX エネルギー補償
//   ・エリアライト（LTC）
//   ・トーンマップ / カラーグレーディング
//   ・レンズ効果（ビネット / 色収差 / フィルムグレイン）
//   ・ブルーム（デュアルフィルタ）/ レンズフレア
//   ・天候（雨 / 濡れ / 水たまり / 雪）
//   ・半透明（OIT / RT 屈折）
//   ・ReSTIR GI
//   値は PostProcessParams（b0 / forward b6）末尾の拡張定数で GPU に渡す。
// =============================================================================================
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include "science/meteorology/weatherfield.h"
#include "science/meteorology/weatherlightning.h"

enum class ToneMapper : int
{
    AcesApprox = 0,
    AgX = 1,
    AcesFitted = 2,
    PbrNeutral = 3,
    GranTurismo = 4 // GT トーンマッパー（内村 2017）。中間調が線形でアニメ調の色を崩さない
};

struct RenderQualitySettings
{
    // --- 物理ベース描画（PBR） ---
    bool EnergyCompensation = true; // 多重散乱 GGX のエネルギー補償（DFG LUT）
    bool AreaLights = true;         // 矩形ライト（LTC）
    // --- トーンマップ / グレーディング ---
    ToneMapper Tonemapper = ToneMapper::AgX;
    bool AgXPunchy = false;
    float Contrast = 1.0f;
    float Saturation = 1.0f;
    float Vibrance = 0.0f;
    float Temperature = 0.0f; // -1(青) .. +1(黄)
    float Tint = 0.0f;        // -1(緑) .. +1(マゼンタ)
    DirectX::XMFLOAT3 Lift = {0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT3 Gamma = {1.0f, 1.0f, 1.0f};
    DirectX::XMFLOAT3 Gain = {1.0f, 1.0f, 1.0f};
    // GT トーンマッパーのパラメーター（P：最大輝度、a：コントラスト、m：線形部の開始、l：線形部の長さ、c：黒の締まり）
    float GtMaxBrightness = 1.0f;
    float GtContrast = 1.0f;
    float GtLinearStart = 0.22f;
    float GtLinearLength = 0.4f;
    float GtBlackTightness = 1.33f;
    // --- レンズ ---
    float Vignette = 0.0f;
    float VignetteSmoothness = 0.45f;
    float ChromaticAberration = 0.0f; // 画面端でのずれ（ピクセル）
    float FilmGrain = 0.0f;
    // --- ブルーム / フレア ---
    bool DualBloom = true; // 有効時は従来の Bloom ポストプロセスを置き換える
    float BloomIntensity = 0.06f;
    float BloomThreshold = 1.0f; // 0 で物理ベース（しきい値なし）
    float BloomRadius = 0.85f;   // アップサンプル時のフィルタ半径
    int BloomLevels = 6;
    // ディフュージョン（ソフトフォーカス）：にじませた像を「比較（明）」で重ねる。肌や衣装をやわらかく見せる
    bool Diffusion = false;
    float DiffusionAmount = 0.35f;
    float DiffusionRadius = 6.0f; // 1080p 換算のピクセル
    bool LensFlare = false;
    float LensFlareIntensity = 0.35f;
    float LensFlareHalo = 0.25f;
    // --- 太陽のレンズフレア（大気シミュレーションの太陽から生成） ---
    bool SunFlare = true;
    float SunFlareIntensity = 1.0f;  // 全体
    float SunFlareGlare = 1.0f;      // 太陽の周りのにじみ（ベーリンググレア）
    float SunFlareStarburst = 1.0f;  // 光芒（絞り羽根の回折）
    float SunFlareGhosts = 1.0f;     // ゴースト（レンズ面の反射）
    float SunFlareHalo = 0.5f;       // 虹色のリング
    float SunFlareAnamorphic = 0.0f; // 横方向のストリーク
    int SunFlareBlades = 6;          // 絞り羽根の枚数（ゴーストの多角形 / 光芒の本数）
    // --- 天候 ---
    bool WeatherEnabled = false;
    float RainIntensity = 0.0f; // 雨粒（画面）と濡れの進行速度
    float Wetness = 0.0f;       // 0..1 濡れ（暗く・ツヤ）
    float Puddles = 0.0f;       // 0..1 水たまり（上向きの面）
    float Snow = 0.0f;          // 0..1 積雪（上向きの面）
    float SnowFall = 0.0f;      // 降雪（画面）
    float WindX = 0.2f, WindZ = 0.0f;
    bool AutoWetness = true; // 雨量に応じて濡れ・水たまりを時間変化させる
    Science::WeatherFieldSettings ProceduralWeather; // オプトイン。手動設定とは独立。
    bool RoofWeatherOcclusion = true;
    bool DistantRain = true;
    bool Lightning = true;
    // --- 半透明 ---
    bool OrderIndependentTransparency = true;
    bool RaytracedRefraction = true;
    // --- ReSTIRによる大域照明（ReSTIR GI） ---
    bool ReSTIRGI = true;
    bool RtxdiGI = false; // GI リザーバーの統合・正規化に RTXDI SDK を使う
    int ReSTIRTemporalMaxM = 20; // 時間方向の履歴上限
    int ReSTIRSpatialSamples = 4;
    float ReSTIRSpatialRadius = 24.0f; // ピクセル
    bool ReSTIRSpatialVisibility = true;
};

class RenderQuality final
{
  public:
    using Settings = RenderQualitySettings;

    static Settings& Get()
    {
        return s_Settings;
    }

    // 0: raw traced GI, 1: engine ReSTIR, 2: RTXDI SDK reservoir core.
    static int GetGiResamplingMode()
    {
        static const int overrideMode = []() {
            char value[24]{};
            GetEnvironmentVariableA("DX12_GI_RESAMPLING", value, sizeof(value));
            if (strcmp(value, "raw") == 0)
            {
                return 0;
            }
            if (strcmp(value, "native") == 0)
            {
                return 1;
            }
            if (strcmp(value, "rtxdi") == 0)
            {
                return 2;
            }
            return -1;
        }();
        if (overrideMode >= 0)
        {
            return overrideMode;
        }
        if (!s_Settings.ReSTIRGI)
        {
            return 0;
        }
        return s_Settings.RtxdiGI ? 2 : 1;
    }

    // 設定を拡張 PostProcessParams ブロック（11 x float4）に詰める。
    static void Pack(DirectX::XMFLOAT4* out, float time, unsigned frame, bool oitActive, bool refractionActive)
    {
        Settings& s = s_Settings;
        out[0] = {static_cast<float>(s.Tonemapper), (std::max)(0.0f, s.Contrast), (std::max)(0.0f, s.Saturation),
                  s.Vibrance};
        out[1] = {std::clamp(s.Temperature, -1.0f, 1.0f), std::clamp(s.Tint, -1.0f, 1.0f), s.AgXPunchy ? 1.0f : 0.0f,
                  std::clamp(s.GtBlackTightness, 1.0f, 3.0f)};
        out[2] = {s.Lift.x, s.Lift.y, s.Lift.z, 0.0f};
        out[3] = {(std::max)(0.05f, s.Gamma.x), (std::max)(0.05f, s.Gamma.y), (std::max)(0.05f, s.Gamma.z), 0.0f};
        out[4] = {(std::max)(0.0f, s.Gain.x), (std::max)(0.0f, s.Gain.y), (std::max)(0.0f, s.Gain.z), 0.0f};
        out[5] = {std::clamp(s.Vignette, 0.0f, 1.0f), std::clamp(s.VignetteSmoothness, 0.01f, 1.0f),
                  std::clamp(s.ChromaticAberration, 0.0f, 16.0f), std::clamp(s.FilmGrain, 0.0f, 1.0f)};
        out[6] = {time, static_cast<float>(frame & 0xffff), 0.0f, 0.0f};
        const bool weather = s.WeatherEnabled;
        out[7] = {weather ? std::clamp(GetEffectiveWetness(), 0.0f, 1.0f) : 0.0f,
                  weather ? std::clamp(GetEffectivePuddles(), 0.0f, 1.0f) : 0.0f,
                  weather ? std::clamp(GetEffectiveSnowCover(), 0.0f, 1.0f) : 0.0f,
                  weather ? std::clamp(GetEffectiveRain(), 0.0f, 1.0f) : 0.0f};
        out[8] = {weather ? std::clamp(GetEffectiveSnowFall(), 0.0f, 1.0f) : 0.0f, GetEffectiveWindX(),
                  GetEffectiveWindZ(), 0.0f};
        out[9] = {s.EnergyCompensation ? 1.0f : 0.0f, s.AreaLights ? 1.0f : 0.0f, oitActive ? 1.0f : 0.0f,
                  refractionActive ? 1.0f : 0.0f};
        // GT トーンマッパー（ToneMapping.hlsli: GranTurismoToneMap）
        out[10] = {std::clamp(s.GtMaxBrightness, 0.5f, 4.0f), std::clamp(s.GtContrast, 0.2f, 3.0f),
                   std::clamp(s.GtLinearStart, 0.01f, 0.9f), std::clamp(s.GtLinearLength, 0.0f, 0.95f)};
    }

    // Main camera weather is advanced exactly once before any lighting pass.
    // Never overwrite the authored manual sliders or advance in Pack().
    static void AdvanceWeatherFrame(float deltaTime, double xMeters, double zMeters, float temperatureCelsius,
                                    uint64_t sceneGeneration, float cameraRightX, float cameraRightZ)
    {
        if (!s_Settings.WeatherEnabled || !s_Settings.ProceduralWeather.Enabled)
        {
            if (s_WeatherFrameReady)
            {
                s_WeatherField.Reset();
                s_WeatherFrameReady = false;
                ResetWeatherScene();
            }
            return;
        }
        if (!s_WeatherFrameReady || s_WeatherSceneGeneration != sceneGeneration)
        {
            s_WeatherField.Reset();
            ResetWeatherScene();
            s_WeatherSceneGeneration = sceneGeneration;
        }
        const float dt = std::clamp(std::isfinite(deltaTime) ? deltaTime : 0.0f, 0.0f, 0.25f);
        s_WeatherSample = s_WeatherField.Update(s_Settings.ProceduralWeather, dt, xMeters, zMeters, temperatureCelsius);
        // Convert SI wind to existing screen-effect controls. The right axis comes from the view matrix.
        const float projected = s_WeatherSample.WindX * cameraRightX + s_WeatherSample.WindZ * cameraRightZ;
        s_WeatherScreenWind = std::clamp(std::isfinite(projected) ? projected / 7.5f : 0.0f, -5.0f, 5.0f);
        s_WeatherFrameReady = true;
    }

    static bool HasProceduralWeather()
    {
        return s_WeatherFrameReady && s_Settings.WeatherEnabled && s_Settings.ProceduralWeather.Enabled;
    }

    static void SetWeatherShelter(float exposure)
    {
        s_WeatherShelter = std::clamp(std::isfinite(exposure) ? exposure : 1.0f, 0.0f, 1.0f);
    }
    static float GetWeatherShelter()
    {
        return HasProceduralWeather() && s_Settings.RoofWeatherOcclusion ? s_WeatherShelter : 1.0f;
    }
    static float GetScreenRain() { return GetEffectiveRain() * GetWeatherShelter(); }
    static float GetScreenSnow() { return GetEffectiveSnowFall() * GetWeatherShelter(); }

    // Weather-space ground/cloud heights retain the renderer's scene origin and SI scale.
    // Pack the strike relative to today's camera even while its actual world-space path is frozen.
    static void AdvanceWeatherScene(float dt, double x, double y, double z, double groundY, double cloudY,
                                    float metersPerUnit, bool cloudLayerValid)
    {
        if (!HasProceduralWeather() || !cloudLayerValid || !std::isfinite(x) || !std::isfinite(y) ||
            !std::isfinite(z) || !std::isfinite(groundY) ||
            !std::isfinite(cloudY) || !std::isfinite(metersPerUnit) || metersPerUnit <= 0 || cloudY <= groundY)
        {
            s_WeatherSceneReady = false;
            s_LightningTimeline.Reset();
            s_WeatherLightning = {};
            return;
        }
        s_WeatherSceneReady = true;
        s_WeatherGroundRelative = static_cast<float>(groundY - y);
        s_WeatherCloudRelative = static_cast<float>(cloudY - y);
        s_WeatherMetersPerUnit = metersPerUnit;
        s_WeatherObserverWorld = {static_cast<float>(x / metersPerUnit), static_cast<float>(y / metersPerUnit),
                                  static_cast<float>(z / metersPerUnit)};
        const auto& band = s_WeatherSample.Band;
        const bool storm = s_Settings.Lightning && s_WeatherSample.CloudCoverage >= 0.82f &&
                           band.FieldA[3] + band.FieldB[3] >= 0.85f;
        s_LightningTimeline.Advance(std::clamp(std::isfinite(dt) ? dt : 0.0f, 0.0f, 0.25f), storm,
                                    band.Identity[0], x, z, groundY, cloudY, [&](double px, double pz) {
            return Science::WeatherField::RainBandWeightAt(band, px - x, pz - z) >= 0.25f;
        });
        s_WeatherLightning = s_LightningTimeline.Pack(x, y, z);
    }

    static unsigned GetWeatherWorldFlags()
    {
        if (!HasProceduralWeather() || !s_WeatherSceneReady) return 0;
        const auto& band = s_WeatherSample.Band;
        return (s_Settings.DistantRain && band.FieldA[3] > 0.001f ? 256u : 0u) |
               (s_Settings.Lightning && s_WeatherLightning.Signal.w > 0.5f ? 512u : 0u);
    }
    static const Science::WeatherLightning::StrikeGpu& GetWeatherLightning() { return s_WeatherLightning; }
    static float GetWeatherGroundRelative() { return s_WeatherGroundRelative; }
    static float GetWeatherCloudRelative() { return s_WeatherCloudRelative; }
    static float GetWeatherMetersPerUnit() { return s_WeatherMetersPerUnit; }
    static DirectX::XMFLOAT3 GetWeatherObserverWorld() { return s_WeatherObserverWorld; }

    // A changed weather medium must not retain an optically unrelated froxel history.
    static bool WeatherFogHistoryCompatible(bool previousActive, float previousExtinction,
                                            bool active, float extinction)
    {
        if (previousActive != active)
        {
            return false;
        }
        if (!active)
        {
            return true; // Legacy weather and gas keep their original policy.
        }
        return std::isfinite(previousExtinction) && std::isfinite(extinction) &&
               previousExtinction >= 0 && extinction >= 0 &&
               extinction <= 2.0f * previousExtinction && previousExtinction <= 2.0f * extinction;
    }

    static const Science::WeatherFieldSample& GetWeatherSample() { return s_WeatherSample; }
    static float GetEffectiveRain() { return HasProceduralWeather() ? s_WeatherSample.Rain : s_Settings.RainIntensity; }
    static float GetEffectiveSnowFall() { return HasProceduralWeather() ? s_WeatherSample.Snow : s_Settings.SnowFall; }
    static float GetEffectiveSnowCover() { return HasProceduralWeather() ? s_WeatherSample.SnowCover : s_Settings.Snow; }
    static float GetEffectiveWindX() { return HasProceduralWeather() ? s_WeatherScreenWind : s_Settings.WindX; }
    static float GetEffectiveWindZ() { return HasProceduralWeather() ? s_WeatherSample.WindZ / 7.5f : s_Settings.WindZ; }

    static float GetEffectiveWetness()
    {
        return HasProceduralWeather() ? (s_Settings.AutoWetness ? s_WeatherSample.Wetness : s_Settings.Wetness)
                                      : s_EffectiveWetness;
    }

    static float GetEffectivePuddles()
    {
        return HasProceduralWeather() ? (s_Settings.AutoWetness ? s_WeatherSample.Puddles : s_Settings.Puddles)
                                      : s_EffectivePuddles;
    }

    // 雨で徐々に表面が濡れて水たまりができ、止んだ後はゆっくり乾く。
    static void Tick(float deltaTime)
    {
        if (HasProceduralWeather())
        {
            return;
        }
        Settings& s = s_Settings;
        deltaTime = std::clamp(deltaTime, 0.0f, 0.25f);
        if (!s.WeatherEnabled || !s.AutoWetness)
        {
            s_EffectiveWetness = s.Wetness;
            s_EffectivePuddles = s.Puddles;
            return;
        }
        const float rain = std::clamp(s.RainIntensity, 0.0f, 1.0f);
        const float wetTarget = (std::max)(s.Wetness, rain > 0.01f ? 1.0f : 0.0f);
        const float puddleTarget = (std::max)(s.Puddles, rain * 0.85f);
        const float wetRate = rain > 0.01f ? 0.15f + rain * 0.6f : 0.04f;
        const float puddleRate = rain > 0.01f ? 0.03f + rain * 0.12f : 0.015f;
        s_EffectiveWetness += std::clamp(wetTarget - s_EffectiveWetness, -wetRate * deltaTime, wetRate * deltaTime);
        s_EffectivePuddles +=
            std::clamp(puddleTarget - s_EffectivePuddles, -puddleRate * deltaTime, puddleRate * deltaTime);
    }

  private:
    static void ResetWeatherScene()
    {
        s_WeatherSceneReady = false;
        s_WeatherShelter = 1.0f;
        s_LightningTimeline.Reset();
        s_WeatherLightning = {};
    }
    static inline bool s_WeatherSceneReady = false;
    static inline float s_WeatherGroundRelative = 0, s_WeatherCloudRelative = 0, s_WeatherMetersPerUnit = 1;
    static inline float s_WeatherShelter = 1.0f;
    static inline DirectX::XMFLOAT3 s_WeatherObserverWorld{};
    static inline Science::WeatherLightning::Timeline s_LightningTimeline{};
    static inline Science::WeatherLightning::StrikeGpu s_WeatherLightning{};
    static inline Science::WeatherField s_WeatherField{};
    static inline Science::WeatherFieldSample s_WeatherSample{};
    static inline bool s_WeatherFrameReady = false;
    static inline uint64_t s_WeatherSceneGeneration = 0;
    static inline float s_WeatherScreenWind = 0.0f;

    static inline Settings s_Settings{};
    static inline float s_EffectiveWetness = 0.0f;
    static inline float s_EffectivePuddles = 0.0f;
};


