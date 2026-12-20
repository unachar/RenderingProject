#include "pch.h"
#include "simulationconfiguration.h"
#include "atmosphere.h"
#include "daynightcycle.h"
#include "raytracing.h"
#include "proceduralscene.h"
#include <sstream>
#include <stdexcept>
#include <cmath>

namespace
{
    float ReadFloat(istream& stream, float minimum, float maximum)
    {
        float value = 0.0f;
        if (!(stream >> value) || !isfinite(value))
        {
            throw invalid_argument("Invalid simulation setting");
        }
        return clamp(value, minimum, maximum);
    }

    void RequireValidRecord(istream& stream)
    {
        if (stream.fail())
        {
            throw invalid_argument("Incomplete simulation setting");
        }
        string extra;
        if (stream >> extra)
        {
            throw invalid_argument("Unexpected simulation setting field");
        }
    }
}

void SimulationConfiguration::Save(ostream& stream)
{
    const auto& cycle = DayNightCycle::GetSettings();
    const auto& rays = Raytracing::GetSettings();
    const auto& air = Atmosphere::GetParameters();
    stream << "procedural_live_update=" << ProceduralScene::GetLiveUpdate() << '\n';
    stream << "sun_cycle=" << cycle.TimeDriven << ' ' << cycle.Running << ' ' << cycle.PreviewInEditor << ' '
           << cycle.AutomaticLighting << ' ' << cycle.Hours << ' ' << cycle.Latitude << ' ' << cycle.DayOfYear << ' '
           << cycle.DayDurationSeconds << ' ' << cycle.OrbitRadius << ' ' << cycle.DayIntensity << ' '
           << cycle.SkyIntensity << ' ' << cycle.StarBrightness << '\n';
    stream << "raytracing=" << rays.Enabled << ' ' << rays.Shadows << ' ' << rays.AmbientOcclusion << ' '
           << rays.Samples << ' ' << rays.ShadowDistance << ' ' << rays.AmbientRadius << ' ' << rays.NormalBias << ' '
           << rays.SunAngularRadius << '\n';
    stream << "raytracing_denoise=" << rays.Denoise << '\n';
    stream << "raytracing_denoiser_type=" << static_cast<int>(rays.RadianceDenoiser) << '\n';
    stream << "raytracing_reflections=" << rays.Reflections << '\n';
    stream << "raytracing_mode=" << static_cast<int>(rays.RenderMode) << '\n';
    stream << "atmosphere=" << air.Enabled << ' ' << air.PhysicalSky << ' ' << air.RayleighStrength << ' '
           << air.MieStrength << ' ' << air.Density << ' ' << air.HeightFalloff << ' ' << air.Extinction << ' '
           << air.MieG << ' ' << air.DistanceScale << ' ' << air.LightShaftStrength << ' ' << air.LightShaftBlur << ' '
           << air.AmbientStrength << ' ' << air.RayleighColor.x << ' ' << air.RayleighColor.y << ' '
           << air.RayleighColor.z << ' ' << air.MieColor.x << ' ' << air.MieColor.y << ' ' << air.MieColor.z << '\n';
    // 高さフォグは別の行に保存する（この行が無い既存の設定は既定値＝無効のまま読める）。
    stream << "height_fog=" << air.HeightFogEnabled << ' ' << air.HeightFogVisibility << ' ' << air.HeightFogBaseHeight
           << ' ' << air.HeightFogScaleHeight << ' ' << air.HeightFogAnisotropy << ' ' << air.HeightFogAlbedo.x << ' '
           << air.HeightFogAlbedo.y << ' ' << air.HeightFogAlbedo.z << ' ' << air.HeightFogSkyLight << ' '
           << air.HeightFogShaftDistance << ' ' << air.HeightFogMaxDistance << '\n';
    // むら・風・多重散乱・気象モードも別の行にする（この行が無い設定は既定値で読める）。
    stream << "height_fog_detail=" << air.HeightFogNoiseAmount << ' ' << air.HeightFogNoiseScale << ' '
           << air.HeightFogWindSpeed << ' ' << air.HeightFogWindDirection << ' ' << air.HeightFogMultipleScattering
           << ' ' << air.HeightFogWeatherDriven << ' ' << air.HeightFogDiurnalRange << '\n';
}

bool SimulationConfiguration::TryLoad(const string& key, const string& value)
{
    istringstream record(value);
    if (key == "procedural_live_update")
    {
        int enabled = -1;
        record >> enabled;
        RequireValidRecord(record);
        if (enabled != 0 && enabled != 1)
        {
            throw invalid_argument("Invalid procedural live update setting");
        }
        ProceduralScene::SetLiveUpdate(enabled != 0);
        return true;
    }
    if (key == "sun_cycle")
    {
        DayNightCycle::Settings cycle;
        record >> cycle.TimeDriven >> cycle.Running >> cycle.PreviewInEditor >> cycle.AutomaticLighting;
        cycle.Hours = ReadFloat(record, 0.0f, 24.0f);
        cycle.Latitude = ReadFloat(record, -89.0f, 89.0f);
        record >> cycle.DayOfYear;
        cycle.DayOfYear = clamp(cycle.DayOfYear, 1, 365);
        cycle.DayDurationSeconds = ReadFloat(record, 1.0f, 86400.0f);
        cycle.OrbitRadius = ReadFloat(record, 10.0f, 1000.0f);
        cycle.DayIntensity = ReadFloat(record, 0.0f, 20.0f);
        cycle.SkyIntensity = ReadFloat(record, 0.0f, 30.0f);
        cycle.StarBrightness = ReadFloat(record, 0.0f, 1.0f);
        RequireValidRecord(record);
        DayNightCycle::GetSettings() = cycle;
        return true;
    }
    if (key == "raytracing")
    {
        auto rays = Raytracing::GetSettings();
        // モード選択が導入される前に保存した設定は、完全な RT パイプラインを使っていた。
        rays.RenderMode = Raytracing::Mode::Full;
        record >> rays.Enabled >> rays.Shadows >> rays.AmbientOcclusion >> rays.Samples;
        rays.Samples = clamp(rays.Samples, 1, 8);
        rays.ShadowDistance = ReadFloat(record, 1.0f, 50000.0f);
        rays.AmbientRadius = ReadFloat(record, 0.05f, 10.0f);
        rays.NormalBias = ReadFloat(record, 0.001f, 0.1f);
        rays.SunAngularRadius = ReadFloat(record, 0.0f, 0.05f);
        RequireValidRecord(record);
        Raytracing::GetSettings() = rays;
        return true;
    }
    if (key == "raytracing_mode")
    {
        int mode = -1;
        record >> mode;
        RequireValidRecord(record);
        if (mode < 0 || mode > 1)
        {
            throw invalid_argument("Invalid raytracing mode");
        }
        Raytracing::GetSettings().RenderMode = static_cast<Raytracing::Mode>(mode);
        return true;
    }
    if (key == "raytracing_denoise")
    {
        int enabled = -1;
        record >> enabled;
        RequireValidRecord(record);
        if (enabled != 0 && enabled != 1)
        {
            throw invalid_argument("Invalid NRD setting");
        }
        Raytracing::GetSettings().Denoise = enabled != 0;
        return true;
    }
    if (key == "raytracing_denoiser_type")
    {
        int type = -1;
        record >> type;
        RequireValidRecord(record);
        if (type < 0 || type > 1)
        {
            throw invalid_argument("Invalid radiance denoiser type");
        }
        Raytracing::GetSettings().RadianceDenoiser = static_cast<Raytracing::DenoiserType>(type);
        return true;
    }
    if (key == "raytracing_reflections")
    {
        int enabled = -1;
        record >> enabled;
        RequireValidRecord(record);
        if (enabled != 0 && enabled != 1)
        {
            throw invalid_argument("Invalid reflection setting");
        }
        Raytracing::GetSettings().Reflections = enabled != 0;
        return true;
    }
    if (key == "atmosphere")
    {
        AtmosphereParameters air;
        record >> air.Enabled >> air.PhysicalSky;
        air.RayleighStrength = ReadFloat(record, 0.0f, 4.0f);
        air.MieStrength = ReadFloat(record, 0.0f, 2.0f);
        air.Density = ReadFloat(record, 0.0f, 3.0f);
        air.HeightFalloff = ReadFloat(record, 0.0f, 1.0f);
        air.Extinction = ReadFloat(record, 0.0f, 2.0f);
        air.MieG = ReadFloat(record, -0.95f, 0.95f);
        air.DistanceScale = ReadFloat(record, 0.001f, 0.25f);
        air.LightShaftStrength = ReadFloat(record, 0.0f, 4.0f);
        air.LightShaftBlur = ReadFloat(record, 0.0f, 1.0f);
        air.AmbientStrength = ReadFloat(record, 0.0f, 1.0f);
        air.RayleighColor.x = ReadFloat(record, 0.0f, 10.0f);
        air.RayleighColor.y = ReadFloat(record, 0.0f, 10.0f);
        air.RayleighColor.z = ReadFloat(record, 0.0f, 10.0f);
        air.MieColor.x = ReadFloat(record, 0.0f, 10.0f);
        air.MieColor.y = ReadFloat(record, 0.0f, 10.0f);
        air.MieColor.z = ReadFloat(record, 0.0f, 10.0f);
        RequireValidRecord(record);
        // "atmosphere" 行は高さフォグを含まない。先に読んだ "height_fog" 行の値を保つ。
        const AtmosphereParameters& current = Atmosphere::GetParameters();
        air.HeightFogEnabled = current.HeightFogEnabled;
        air.HeightFogVisibility = current.HeightFogVisibility;
        air.HeightFogBaseHeight = current.HeightFogBaseHeight;
        air.HeightFogScaleHeight = current.HeightFogScaleHeight;
        air.HeightFogAnisotropy = current.HeightFogAnisotropy;
        air.HeightFogAlbedo = current.HeightFogAlbedo;
        air.HeightFogSkyLight = current.HeightFogSkyLight;
        air.HeightFogShaftDistance = current.HeightFogShaftDistance;
        air.HeightFogMaxDistance = current.HeightFogMaxDistance;
        air.HeightFogNoiseAmount = current.HeightFogNoiseAmount;
        air.HeightFogNoiseScale = current.HeightFogNoiseScale;
        air.HeightFogWindSpeed = current.HeightFogWindSpeed;
        air.HeightFogWindDirection = current.HeightFogWindDirection;
        air.HeightFogMultipleScattering = current.HeightFogMultipleScattering;
        air.HeightFogWeatherDriven = current.HeightFogWeatherDriven;
        air.HeightFogDiurnalRange = current.HeightFogDiurnalRange;
        Atmosphere::GetMutableParameters() = air;
        return true;
    }
    if (key == "height_fog")
    {
        AtmosphereParameters& air = Atmosphere::GetMutableParameters();
        int enabled = -1;
        record >> enabled;
        if (enabled != 0 && enabled != 1)
        {
            throw invalid_argument("Invalid height fog setting");
        }
        const float visibility = ReadFloat(record, 1.0f, 1.0e6f);
        const float baseHeight = ReadFloat(record, -1.0e5f, 1.0e5f);
        const float scaleHeight = ReadFloat(record, 0.5f, 1.0e5f);
        const float anisotropy = ReadFloat(record, -0.9f, 0.95f);
        const float albedoR = ReadFloat(record, 0.0f, 1.0f);
        const float albedoG = ReadFloat(record, 0.0f, 1.0f);
        const float albedoB = ReadFloat(record, 0.0f, 1.0f);
        const float skyLight = ReadFloat(record, 0.0f, 10.0f);
        const float shaftDistance = ReadFloat(record, 1.0f, 1.0e5f);
        const float maxDistance = ReadFloat(record, 1.0f, 1.0e6f);
        RequireValidRecord(record);
        air.HeightFogEnabled = enabled != 0;
        air.HeightFogVisibility = visibility;
        air.HeightFogBaseHeight = baseHeight;
        air.HeightFogScaleHeight = scaleHeight;
        air.HeightFogAnisotropy = anisotropy;
        air.HeightFogAlbedo = {albedoR, albedoG, albedoB};
        air.HeightFogSkyLight = skyLight;
        air.HeightFogShaftDistance = shaftDistance;
        air.HeightFogMaxDistance = maxDistance;
        return true;
    }
    if (key == "height_fog_detail")
    {
        AtmosphereParameters& air = Atmosphere::GetMutableParameters();
        const float noiseAmount = ReadFloat(record, 0.0f, 1.0f);
        const float noiseScale = ReadFloat(record, 1.0f, 1.0e5f);
        const float windSpeed = ReadFloat(record, 0.0f, 200.0f);
        const float windDirection = ReadFloat(record, -360.0f, 720.0f);
        const float multipleScattering = ReadFloat(record, 0.0f, 1.0f);
        int weatherDriven = -1;
        record >> weatherDriven;
        if (weatherDriven != 0 && weatherDriven != 1)
        {
            throw invalid_argument("Invalid height fog weather setting");
        }
        const float diurnalRange = ReadFloat(record, 0.0f, 50.0f);
        RequireValidRecord(record);
        air.HeightFogNoiseAmount = noiseAmount;
        air.HeightFogNoiseScale = noiseScale;
        air.HeightFogWindSpeed = windSpeed;
        air.HeightFogWindDirection = windDirection;
        air.HeightFogMultipleScattering = multipleScattering;
        air.HeightFogWeatherDriven = weatherDriven != 0;
        air.HeightFogDiurnalRange = diurnalRange;
        return true;
    }
    return false;
}
