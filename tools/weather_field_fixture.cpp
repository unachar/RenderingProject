#include "science/meteorology/weatherfield.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

using namespace Science;

namespace
{
    int checks = 0;

    void Check(bool ok, const char* name)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL %s after %d checks\n", name, checks);
            std::exit(1);
        }
        ++checks;
    }

    auto Channels(const WeatherFieldSample& s)
    {
        return std::array<float, 9>{s.Rain,    s.Snow,      s.CloudCoverage, s.Fog,  s.Wetness,
                                    s.Puddles, s.SnowCover, s.WindX,         s.WindZ};
    }

    bool Close(const WeatherFieldSample& a, const WeatherFieldSample& b, float tolerance)
    {
        const auto x = Channels(a), y = Channels(b);
        for (size_t i = 0; i < x.size(); ++i)
        {
            if (!(std::abs(x[i] - y[i]) <= tolerance))
            {
                return false;
            }
        }
        return true;
    }
}

int main()
{
    WeatherField f;
    WeatherFieldSettings s;
    Check(!s.Enabled && Close(f.Update(s, 1, 0, 0, 20), {}, 0), "defaults to neutral disabled");
    s.Enabled = true;
    s.FrontWidthMeters = 500;
    s.FrontSpeedMetersPerSecond = 10;
    s.WindDirectionDegrees = 0;
    s.TransitionSeconds = 0;
    s.Preset = 3;
    double coreX = 0;
    float peak = 0, valley = 1;
    for (int i = -300; i <= 300; ++i)
    {
        const auto a = f.Update(s, 0, i * 10., 20, 15);
        const auto b = f.Update(s, 0, i * 10., 20, -10);
        const auto c = f.Update(s, 0, i * 10., 20, 0.5f);
        Check(a.Snow == 0 && b.Rain == 0 && std::abs(a.Rain - b.Snow) < 1.e-6f &&
                  std::abs(c.Rain + c.Snow - a.Rain) < 1.e-6f,
              "temperature partition conserves precipitation intensity");
        Check(a.WindX > 0 && std::abs(a.WindZ) < 1.e-4f, "wind bearing +X");
        if (a.Rain > peak)
        {
            peak = a.Rain;
            coreX = i * 10.;
        }
        valley = std::min(a.Rain, valley);
        if (a.Rain > 0.1)
        {
            Check(c.Rain > 0 && c.Snow > 0, "mixed precipitation near freezing");
        }
    }
    Check(peak > 0.7f && valley == 0, "storm has both a wet and a dry zone");
    // The front is not a repeating screen-aligned mask: neighbouring bands have distinct spans and meanders.
    bool varied = false;
    for (int i = -150; i <= 150; ++i)
    {
        auto here = f.Update(s, 0, i * 4., 20, 15);
        auto next = f.Update(s, 0, i * 4. + 3 * s.FrontWidthMeters, 20, 15);
        varied |= std::abs(here.Rain - next.Rain) > .1f;
        Check(here.RegionalWindX == next.RegionalWindX && here.RegionalWindZ == next.RegionalWindZ,
              "regional horizontal advection is camera-independent");
    }
    Check(varied, "successive fronts are not identical");
    const auto initial = f.Update(s, 0, coreX, 20, 15);
    const auto elsewhere = f.Update(s, 0, coreX + 1975.0, 550, 15);
    Check(initial.CloudCoverage == elsewhere.CloudCoverage, "regional cloud signal independent of observer");
    WeatherField moved;
    moved.Update(s, 0, coreX, 20, 15);
    for (int i = 1; i <= 400; ++i)
    {
        auto a = moved.Update(s, .1, coreX + i, 20, 15);
        Check(std::abs(a.Rain - initial.Rain) < 3.e-5f, "moving with the front retains its rain band");
    }
    auto wet = moved.Update(s, 0, coreX + 400, 20, 15);
    Check(wet.Wetness > .3f && wet.Puddles > .02f && wet.SnowCover == 0, "liquid accumulates separately from snow");
    s.Preset = 0;
    auto stop = moved.Update(s, 0, coreX + 400, 20, 15);
    Check(stop.Rain == 0 && stop.Snow == 0 && stop.Wetness == wet.Wetness, "ending rain preserves surface storage");
    for (int i = 0; i < 300; ++i)
    {
        stop = moved.Update(s, .1, coreX + 400, 20, 15);
    }
    Check(stop.Wetness < wet.Wetness && stop.Puddles < wet.Puddles, "drying after rain");
    s.Preset = 3;
    s.FrontSpeedMetersPerSecond = 0;
    f.Reset();
    WeatherFieldSample cold;
    for (int i = 0; i < 600; ++i)
    {
        cold = f.Update(s, .25, coreX, 20, -5);
    }
    Check(cold.SnowCover > .4f && cold.Rain == 0 && cold.Wetness < .01f, "cold precipitation accumulates snow");
    s.Preset = 0;
    auto thaw = cold;
    for (int i = 0; i < 120; ++i)
    {
        thaw = f.Update(s, .25, coreX, 20, 9);
    }
    Check(thaw.SnowCover < cold.SnowCover && thaw.Wetness > cold.Wetness, "melt contributes liquid");
    s.Preset = 3;
    s.TransitionSeconds = 4;
    f.Reset();
    s.Preset = 0;
    auto fair = f.Update(s, 0, coreX, 20, 16);
    s.Preset = 3;
    auto held = f.Update(s, 0, coreX, 20, 16);
    auto rising = f.Update(s, .1, coreX, 20, 16);
    Check(held.CloudCoverage == fair.CloudCoverage && rising.CloudCoverage > fair.CloudCoverage &&
              rising.CloudCoverage - fair.CloudCoverage < .1f,
          "manual change approaches continuously");
    s.Preset = 5;
    s.ForecastSeconds = 6;
    s.FrontSpeedMetersPerSecond = 8;
    WeatherField a, b, other;
    auto different = s;
    different.Seed = s.Seed + 143;
    bool differs = false;
    float minCover = 1, maxCover = 0;
    for (int i = 0; i < 320; ++i)
    {
        const auto one = a.Update(s, .25, coreX, 20, 13);
        WeatherFieldSample many;
        for (int j = 0; j < 15; ++j)
        {
            many = b.Update(s, 1. / 60, coreX, 20, 13);
        }
        Check(Close(one, many, .006f), "forecast and surface response independent of frame rate");
        differs |= !Close(one, other.Update(different, .25, coreX, 20, 13), .035f);
        minCover = std::min(minCover, one.CloudCoverage);
        maxCover = std::max(maxCover, one.CloudCoverage);
    }
    Check(maxCover - minCover > .2 && differs, "seeded forecast evolves and changes with seed");
    WeatherField restarted;
    auto start = restarted.Update(s, 0, coreX, 20, 15);
    a.Reset();
    Check(Close(a.Update(s, 0, coreX, 20, 15), start, 0), "reset restarts deterministically");
    auto off = s;
    off.Enabled = false;
    a.Update(s, 1, coreX, 20, 15);
    a.Update(off, 1, coreX, 20, 15);
    Check(Close(a.Update(s, 0, coreX, 20, 15), start, 0), "disable discards previous history");
    WeatherField east, north;
    auto cardinal = s;
    cardinal.Preset = 3;
    cardinal.TransitionSeconds = 0;
    cardinal.WindDirectionDegrees = 0;
    auto northSettings = cardinal;
    northSettings.WindDirectionDegrees = 90;
    for (int i = -256; i <= 256; ++i)
    {
        auto e = east.Update(cardinal, .01, i * 12., 55, 9);
        auto n = north.Update(northSettings, .01, -55, i * 12., 9);
        Check(std::abs(e.Rain - n.Rain) < 1.e-6f && std::abs(e.WindX - n.WindZ) < 1.e-6f && std::abs(n.WindX) < 1.e-5f,
              "rotating storm and sample coordinates together preserves the footprint");
    }
    WeatherField lock;
    auto was = lock.Update(s, 0, 55, 20, -4);
    auto heldSeed = s;
    for (int i = 0; i < 1000; ++i)
    {
        Check(Close(lock.Update(heldSeed, 0, 55, 20, -4), was, 0), "paused weather is repeatable");
    }
    heldSeed.Seed++;
    lock.Update(heldSeed, .7, 77, 30, 18);
    Check(Close(lock.Update(s, 0, 55, 20, -4), was, 0), "changing the seed restarts without stale deposits");
    const float qnan = std::numeric_limits<float>::quiet_NaN(), inf = std::numeric_limits<float>::infinity();
    s.TransitionSeconds = inf;
    s.FrontWidthMeters = qnan;
    s.FrontSpeedMetersPerSecond = inf;
    s.ForecastSeconds = -1;
    s.WindDirectionDegrees = qnan;
    s.Preset = std::numeric_limits<int>::max();
    for (const double dt : {-1.0, double(qnan), double(inf), 1.e308})
    {
        auto channels = Channels(a.Update(s, dt, 1.e308, -1.e308, qnan));
        for (size_t i = 0; i < channels.size(); ++i)
        {
            Check(std::isfinite(channels[i]) && (i >= 7 || (channels[i] >= 0 && channels[i] <= 1)),
                  "malformed inputs bounded");
        }
    }
    std::printf("Weather field: %d assertions, storm peak %.4f / dry edge %.4f; forecast cloud range %.3f..%.3f\n",
                checks, peak, valley, minCover, maxCover);
}
