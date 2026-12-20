#pragma once
// =============================================================================================
// 高さフォグのシェーダー定数（HLSL: HeightFogParams0..4）
//   LightParams（common.hlsl：大気パス・地表の照明）とフロクセルフォグ（AdvancedEffectsCS）が同じ値を使う。
//   気象（気温・湿度・風）から霧の濃さを決める自動モードもここで計算する。
// =============================================================================================

#include "atmosphere.h"
#include "atmospherelut.h"
#include "daynightcycle.h"
#include "renderquality.h"
#include "temporalhistorycontext.h"
#include "world.h"
#include "science/core/scienceengine.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace HeightFogShader
{
    constexpr UINT kVectorCount = 5;

    // 霧のノイズ（HeightFog.hlsli の HeightFogNoiseCell）が繰り返す周期 [格子]。風で流したオフセットをこの周期で畳む。
    constexpr float kNoisePeriodCells = 256.0f;

    struct Constants
    {
        XMFLOAT4 Params[kVectorCount]{};
    };

    // フロクセルフォグが受け持つ範囲。フロクセルが手前を積分した分は大気パスで重ねない。
    struct FroxelCoverage
    {
        bool Active = false;
        float GeometryStartDistance = 0.0f; // 物体のピクセルで、大気パスが高さフォグを積分し始める距離
        float SkyStartDistance = 0.0f;      // 空のピクセルで同じ距離（フロクセルが空に合成しないなら 0）
    };

    // 気象から求めた地表付近の状態。エディターの表示にも使う。
    struct WeatherState
    {
        float TemperatureCelsius = 0.0f;
        float RelativeHumidityPercent = 0.0f;
        float DewPointCelsius = 0.0f;
        float LiquidWaterGramsPerCubicMeter = 0.0f; // 過飽和で凝結した霧の水
        float HazeVisibilityMeters = 0.0f;          // 湿ったもやの視程
        float FogVisibilityMeters = 0.0f;           // 霧粒の視程（霧が無ければ無限大）
        float VisibilityMeters = 0.0f;              // 実際に使う視程
    };

    // 飽和水蒸気圧 [hPa]（Magnus の式、WMO 2018 の係数）。
    inline float SaturationVaporPressureHectopascals(float celsius)
    {
        return 6.112f * std::exp(17.62f * celsius / (243.12f + celsius));
    }

    inline float DewPointCelsius(float vaporPressureHectopascals)
    {
        const float logRatio = std::log((std::max)(vaporPressureHectopascals, 0.001f) / 6.112f);
        return 243.12f * logRatio / (17.62f - logRatio);
    }

    // 日内変化：最低気温は日の出前（5:30）、最高気温はその 12 時間後。
    inline float DiurnalTemperatureCelsius(float meanCelsius, float dailyRangeKelvin, float hours)
    {
        constexpr float kTwoPi = 6.28318531f;
        constexpr float kColdestHour = 5.5f;
        return meanCelsius - 0.5f * dailyRangeKelvin * std::cos(kTwoPi * (hours - kColdestHour) / 24.0f);
    }

    inline bool UsesWeatherField(const AtmosphereParameters& air)
    {
        return air.Enabled && air.HeightFogEnabled && air.HeightFogWeatherDriven &&
               RenderQuality::HasProceduralWeather();
    }

    // 気象の設定（Science の地表の空気）と時刻から、高さフォグの視程を決める。
    //   ・水蒸気量は一日を通して一定とし、日平均気温での相対湿度から水蒸気圧を決める。
    //   ・夜に気温が露点を下回ると、余った水蒸気が霧粒になる（放射霧）。風が強いと混ざって霧は薄れる。
    //   ・もや：相対湿度による視程（Gultepe et al. 2009, J. Appl. Meteor. Climatol. 48）。
    //   ・霧：液水量 LWC [g/m³] による視程 V = 0.027 / LWC^0.88 [km]（Kunkel 1984）。
    inline WeatherState EvaluateWeather(const AtmosphereParameters& air, float hours)
    {
        const auto& surface = Science::ScienceEngine::Atmosphere();
        WeatherState state;
        const float meanCelsius = surface.SurfaceTemperatureCelsius;
        const float meanHumidity = std::clamp(surface.SurfaceRelativeHumidityPercent, 1.0f, 100.0f) / 100.0f;
        const float vaporPressure = meanHumidity * SaturationVaporPressureHectopascals(meanCelsius);

        state.TemperatureCelsius =
            DiurnalTemperatureCelsius(meanCelsius, (std::max)(air.HeightFogDiurnalRange, 0.0f), hours);
        state.DewPointCelsius = DewPointCelsius(vaporPressure);
        const float saturation = SaturationVaporPressureHectopascals(state.TemperatureCelsius);
        state.RelativeHumidityPercent = (std::min)(vaporPressure / saturation, 1.0f) * 100.0f;

        // 凝結する水蒸気の密度 = (e - es(T)) / (Rv T)。hPa → Pa で ×100、kg → g で ×1000。
        constexpr float kWaterVaporGasConstant = 461.5f; // [J/(kg K)]
        const float excessPascals = (std::max)(vaporPressure - saturation, 0.0f) * 100.0f;
        const float kelvin = state.TemperatureCelsius + 273.15f;
        float liquidWater = excessPascals / (kWaterVaporGasConstant * kelvin) * 1000.0f;
        // 放射霧は風速 2 m/s 以下で最もできやすく、7 m/s を超えると乱流で混ざって消える。
        const float windSpeed = (std::max)(surface.WindSpeedMetersPerSecond, 0.0f);
        liquidWater *= std::clamp(1.0f - (windSpeed - 2.0f) / 5.0f, 0.0f, 1.0f);
        state.LiquidWaterGramsPerCubicMeter = liquidWater;

        const float humidity = state.RelativeHumidityPercent;
        const float hazeKilometers = -0.0177f * humidity * humidity + 1.46f * humidity + 30.8f;
        state.HazeVisibilityMeters = std::clamp(hazeKilometers, 0.5f, 50.0f) * 1000.0f;
        state.FogVisibilityMeters =
            liquidWater > 1.0e-5f ? 27.0f / std::pow(liquidWater, 0.88f) : (std::numeric_limits<float>::max)();
        state.VisibilityMeters =
            std::clamp((std::min)(state.HazeVisibilityMeters, state.FogVisibilityMeters), 30.0f, 50000.0f);
        if (UsesWeatherField(air))
        {
            // Observer-local mist is a visibility envelope, not a second volume or a change
            // to the moisture solver. Keep denser radiation fog; clear passages recover the
            // physical visibility exactly. 250 m is the artistic visibility at full strength.
            const float fog = std::clamp(RenderQuality::GetWeatherSample().Fog, 0.0f, 1.0f);
            if (fog > 0.0f)
                state.VisibilityMeters = (std::min)(state.VisibilityMeters, 250.0f / (std::max)(fog * fog, 1.0e-6f));
        }
        return state;
    }

    // 霧のノイズを風で流すオフセット [格子]。前回の呼び出しからの実時間ぶん進めるので、風を変えても霧は飛ばない。
    // 描画の一時停止とは無関係に進む。
    inline XMFLOAT2 AdvanceNoiseWindOffsetCells(float windSpeed, float windDirectionDegrees, float noiseScale)
    {
        static auto lastTime = std::chrono::steady_clock::now();
        static XMFLOAT2 offset{};
        const auto now = std::chrono::steady_clock::now();
        // 長い停止（ブレークポイントなど）の直後に霧が跳ばないよう、1 回の進みは 0.25 秒までにする。
        const float seconds = (std::min)(std::chrono::duration<float>(now - lastTime).count(), 0.25f);
        lastTime = now;
        const float radians = XMConvertToRadians(windDirectionDegrees);
        const float cells = windSpeed * seconds / noiseScale;
        // 風が吹いていく向き（+X から +Z へ測る）へ霧を動かす＝ノイズの参照位置は逆向きにずれる。
        offset.x = std::fmod(offset.x - std::cos(radians) * cells, kNoisePeriodCells);
        offset.y = std::fmod(offset.y - std::sin(radians) * cells, kNoisePeriodCells);
        return offset;
    }

    // Packed independently by lighting, reflections and froxels. Integrate once per frame,
    // not per Build(), so all consumers sample the same translated noise.
    inline XMFLOAT2 ProceduralWindOffsetCells(float noiseScaleMeters)
    {
        static XMFLOAT2 offset{};
        static uint64_t lastFrame = (std::numeric_limits<uint64_t>::max)();
        static uint64_t lastScene = (std::numeric_limits<uint64_t>::max)();
        const auto frame = TemporalHistory::Context::Capture(0, 0, 0, 0);
        if (frame.SceneGeneration != lastScene || frame.Serial - lastFrame > 1)
        {
            offset = {};
            lastScene = frame.SceneGeneration;
        }
        if (frame.Serial != lastFrame)
        {
            const float rawDt = World::GetRawDeltaTime();
            const float dt = std::isfinite(rawDt) ? std::clamp(rawDt, 0.0f, 0.25f) : 0.0f;
            const auto& weather = RenderQuality::GetWeatherSample();
            const float cellsPerVelocity = dt / noiseScaleMeters;
            offset.x = std::fmod(offset.x - weather.WindX * cellsPerVelocity, kNoisePeriodCells);
            offset.y = std::fmod(offset.y - weather.WindZ * cellsPerVelocity, kNoisePeriodCells);
            lastFrame = frame.Serial;
        }
        return offset;
    }

    // フロクセルフォグより奥で、大気パスが描く媒質（高さフォグ、遠景の大気のかすみ）があるか。
    inline bool NeedsDistantMedia(const AtmosphereParameters& air)
    {
        const bool heightFog = air.Enabled && air.HeightFogEnabled;
        const bool aerialPerspective = air.Enabled && air.PhysicalSky && AtmosphereLut::IsAerialPerspectiveActive();
        return heightFog || aerialPerspective;
    }

    inline Constants Build(const AtmosphereParameters& air, const FroxelCoverage& froxel)
    {
        Constants constants;
        const bool enabled = air.Enabled && air.HeightFogEnabled;
        float visibility = air.HeightFogVisibility;
        float windSpeed = air.HeightFogWindSpeed;
        float windDirection = air.HeightFogWindDirection;
        if (air.HeightFogWeatherDriven)
        {
            visibility = EvaluateWeather(air, DayNightCycle::GetSettings().Hours).VisibilityMeters;
            const auto& surface = Science::ScienceEngine::Atmosphere();
            windSpeed = surface.WindSpeedMetersPerSecond;
            windDirection = surface.WindDirectionDegrees;
        }

        const bool procedural = UsesWeatherField(air);
        float metersPerUnit = 1.0f, groundWorldHeight = 0.0f;
        if (procedural)
        {
            // The forecast uses metres; GPU rays, limits and surface heights use world units.
            const auto& surface = Science::ScienceEngine::Atmosphere();
            metersPerUnit = std::clamp(surface.MetersPerWorldUnit, 0.01f, 1000.0f);
            groundWorldHeight = surface.GroundWorldHeight;
        }

        // Koschmieder の式：視程 V（コントラスト 2%）の媒質の消散係数は 3.912 / V。
        const float extinction = 3.912f / std::clamp(visibility, 1.0f, 1.0e6f);
        constants.Params[0] = {enabled ? 1.0f : 0.0f, extinction * metersPerUnit,
                               procedural ? groundWorldHeight + air.HeightFogBaseHeight / metersPerUnit : air.HeightFogBaseHeight,
                               std::clamp(air.HeightFogScaleHeight, 0.5f, 1.0e5f) / metersPerUnit};
        constants.Params[1] = {std::clamp(air.HeightFogAlbedo.x, 0.0f, 1.0f), std::clamp(air.HeightFogAlbedo.y, 0.0f, 1.0f),
                               std::clamp(air.HeightFogAlbedo.z, 0.0f, 1.0f),
                               std::clamp(air.HeightFogAnisotropy, -0.9f, 0.95f)};

        // z：遠景の大気のかすみのワールド単位 → メートル換算（0 = 適用しない）。LUT はこのフレームの
        // AtmosphereLut::Update（フレーム開始時）で作られている。
        const float shaftDistance = std::clamp(air.HeightFogShaftDistance, 1.0f, 1.0e5f);
        const bool aerialPerspective = air.Enabled && air.PhysicalSky && AtmosphereLut::IsAerialPerspectiveActive();
        const float aerialScale =
            aerialPerspective ? std::clamp(AtmosphereLut::GetSettings().AerialDistanceScale, 0.0f, 1000.0f) : 0.0f;
        constants.Params[2] = {shaftDistance / metersPerUnit,
                               (std::max)(shaftDistance, air.HeightFogMaxDistance) / metersPerUnit,
                               aerialScale, (std::max)(0.0f, air.HeightFogSkyLight)};

        const float noiseScale = std::clamp(air.HeightFogNoiseScale, 1.0f, 1.0e5f);
        const XMFLOAT2 windOffset = procedural
            ? ProceduralWindOffsetCells(noiseScale)
            : AdvanceNoiseWindOffsetCells((std::max)(windSpeed, 0.0f), windDirection, noiseScale);
        constants.Params[3] = {std::clamp(air.HeightFogNoiseAmount, 0.0f, 1.0f), metersPerUnit / noiseScale, windOffset.x,
                               windOffset.y};

        constants.Params[4] = {std::clamp(air.HeightFogMultipleScattering, 0.0f, 1.0f),
                               froxel.Active ? (std::max)(froxel.GeometryStartDistance, 0.0f) : 0.0f,
                               froxel.Active ? (std::max)(froxel.SkyStartDistance, 0.0f) : 0.0f, 0.0f};
        return constants;
    }
} // namespace HeightFogShader
