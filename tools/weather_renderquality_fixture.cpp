#include "rendering/renderquality.h"
#include <cassert>
#include <cmath>
#include <cstdio>
#include <sstream>
#include "editor/configvalue.h"

static bool VisitWeatherConfig(RenderQualitySettings& rq, std::ostream* out,
                               const std::string& key, const std::string& value)
{
    bool matched = false;
    const auto field = [&](const char* name, auto& setting, long double low, long double high) {
        matched |= EditorConfig::Value(out, key, value, name, setting, low, high);
    };
#include "weather_config_fields.inl"
    return matched;
}

int main()
{
    auto& settings = RenderQuality::Get();
    settings = {};
    settings.WeatherEnabled = true;
    settings.RainIntensity = 0.3f;
    settings.SnowFall = 0.2f;
    settings.WindX = -0.7f;
    settings.WindZ = 0.4f;
    settings.Wetness = 0.2f;
    settings.Puddles = 0.1f;
    settings.Snow = 0.12f;
    settings.AutoWetness = false;
    DirectX::XMFLOAT4 params[11];
    RenderQuality::AdvanceWeatherFrame(0.1f, 0, 0, 22, 1, 1, 0);
    RenderQuality::Tick(0.1f);
    RenderQuality::Pack(params, 0, 0, false, false);
    assert(!RenderQuality::HasProceduralWeather());
    assert(params[7].x == 0.2f && params[7].y == 0.1f && params[7].z == 0.12f && params[7].w == 0.3f);
    assert(params[8].x == 0.2f && params[8].y == -0.7f && params[8].z == 0.4f);
    settings.ProceduralWeather.Enabled = true;
    settings.ProceduralWeather.Preset = 3;
    settings.AutoWetness = true;
    float maximumRain = 0, maximumWetness = 0;
    for (int i = 0; i < 800; ++i)
    {
        RenderQuality::AdvanceWeatherFrame(0.125f, 0, 0, 22, 1, 1, 0);
        auto sample = RenderQuality::GetWeatherSample();
        maximumRain = (std::max)(maximumRain, sample.Rain);
        maximumWetness = (std::max)(maximumWetness, sample.Wetness);
        RenderQuality::Tick(0.125f);
        RenderQuality::Pack(params, 0, 0, false, false);
        assert(RenderQuality::HasProceduralWeather());
        assert(params[7].w == sample.Rain && params[8].x == sample.Snow);
        assert(params[7].x == sample.Wetness && params[7].y == sample.Puddles && params[7].z == sample.SnowCover);
        assert(params[8].y == RenderQuality::GetEffectiveWindX());
        assert(settings.RainIntensity == 0.3f && settings.SnowFall == 0.2f && settings.WindX == -0.7f);
    }
    assert(maximumRain > 0.5f && maximumWetness > 0.5f);
    // Shelter affects only the near-camera particles, not the actual ambient weather field.
    RenderQuality::SetWeatherShelter(0.0f);
    assert(RenderQuality::GetScreenRain() == 0 && RenderQuality::GetScreenSnow() == 0);
    assert(RenderQuality::GetEffectiveRain() == RenderQuality::GetWeatherSample().Rain);
    RenderQuality::AdvanceWeatherScene(0.0f, 0, 2, 0, 0, 500, 1, true);
    assert((RenderQuality::GetWeatherWorldFlags() & 256u) != 0);
    settings.DistantRain = false;
    assert((RenderQuality::GetWeatherWorldFlags() & 256u) == 0);
    settings.DistantRain = true;
    bool observedStrike = false;
    for (int i = 0; i < 480; ++i)
    {
        RenderQuality::AdvanceWeatherFrame(0.125f, 0, 0, 22, 1, 1, 0);
        RenderQuality::AdvanceWeatherScene(0.125f, 0, 2, 0, 0, 500, 1, true);
        observedStrike |= (RenderQuality::GetWeatherWorldFlags() & 512u) != 0;
    }
    assert(observedStrike);
    settings.Lightning = false;
    assert((RenderQuality::GetWeatherWorldFlags() & 512u) == 0);
    settings.Lightning = true;
    RenderQuality::AdvanceWeatherFrame(0, 20, 15, -10, 2, 1, 0);
    const auto next = RenderQuality::GetWeatherSample();
    Science::WeatherField fresh;
    const auto expected = fresh.Update(settings.ProceduralWeather, 0, 20, 15, -10);
    assert(RenderQuality::GetWeatherWorldFlags() == 0);
    assert(next.Rain == expected.Rain && next.Snow == expected.Snow && next.Wetness == expected.Wetness && next.SnowCover == expected.SnowCover);
    settings.ProceduralWeather.Enabled = false;
    settings.AutoWetness = false;
    RenderQuality::AdvanceWeatherFrame(0.125f, 0, 0, 22, 2, 1, 0);
    RenderQuality::Tick(0.125f);
    RenderQuality::Pack(params, 0, 0, false, false);
    assert(!RenderQuality::HasProceduralWeather());
    assert(params[7].x == 0.2f && params[7].y == 0.1f && params[7].z == 0.12f && params[7].w == 0.3f);
    settings.WeatherEnabled = false;
    settings.ProceduralWeather.Enabled = true;
    RenderQuality::AdvanceWeatherFrame(0.25f, 0, 0, 22, 2, 1, 0);
    RenderQuality::Pack(params, 0, 0, false, false);
    assert(!RenderQuality::HasProceduralWeather() && params[7].w == 0 && params[8].x == 0);
    assert(RenderQuality::WeatherFogHistoryCompatible(false, 0.01f, false, 3.0f));
    assert(!RenderQuality::WeatherFogHistoryCompatible(false, 0.01f, true, 0.01f));
    assert(!RenderQuality::WeatherFogHistoryCompatible(true, 0.01f, false, 0.01f));
    assert(RenderQuality::WeatherFogHistoryCompatible(true, 0.01f, true, 0.019f));
    assert(!RenderQuality::WeatherFogHistoryCompatible(true, 0.01f, true, 0.03f));
    assert(!RenderQuality::WeatherFogHistoryCompatible(true, 0.02f, true, 0.009f));
    assert(!RenderQuality::WeatherFogHistoryCompatible(true, 0, true, 0.001f));
    assert(RenderQuality::WeatherFogHistoryCompatible(true, 0, true, 0));
    RenderQualitySettings altered{}, loaded{};
    altered.ProceduralWeather = {true, -2147483647, 5, 14.0f, 3230.0f, 27.25f, 43.5f, -135.0f};
    altered.RoofWeatherOcclusion = altered.DistantRain = altered.Lightning = false;
    std::stringstream config;
    VisitWeatherConfig(altered, &config, "", "");
    std::string line;
    unsigned count = 0;
    while (std::getline(config, line))
    {
        const auto split = line.find('=');
        assert(split != std::string::npos && VisitWeatherConfig(loaded, nullptr, line.substr(0, split), line.substr(split+1)));
        ++count;
    }
    assert(count == 11 && loaded.ProceduralWeather.Enabled && loaded.ProceduralWeather.Seed == -2147483647);
    assert(loaded.ProceduralWeather.Preset == 5 && loaded.ProceduralWeather.TransitionSeconds == 14.0f);
    assert(loaded.ProceduralWeather.FrontWidthMeters == 3230.0f && loaded.ProceduralWeather.FrontSpeedMetersPerSecond == 27.25f);
    assert(loaded.ProceduralWeather.ForecastSeconds == 43.5f && loaded.ProceduralWeather.WindDirectionDegrees == -135.0f);
    assert(!loaded.RoofWeatherOcclusion && !loaded.DistantRain && !loaded.Lightning);
    assert(!VisitWeatherConfig(loaded, nullptr, "other.old.field", "1"));
    std::puts("Weather render quality: 800 procedural frames, legacy and disabled compatibility, scene reset PASS");
}
