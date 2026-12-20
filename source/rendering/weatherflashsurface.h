#pragma once

#include "science/meteorology/weatherlightning.h"
#include <algorithm>
#include <cmath>

namespace WeatherFlashSurface
{
    // GPU-only kind, never serialized as a LightType or entered into ECS/MegaLights.
    constexpr unsigned kShadowedPointKind = 6;
    struct Point
    {
        float x, y, z, range, power;
    };

    inline bool Build(const Science::WeatherLightning::StrikeGpu& bolt,
                      float cameraX, float cameraY, float cameraZ, float metresPerUnit, Point& result)
    {
        if (!(bolt.Signal.w > .5f && bolt.Signal.x >= 1.f && std::isfinite(metresPerUnit) && metresPerUnit > 0.f))
        {
            return false;
        }
        // Only a completed leader illuminates the ground. Sample along the *actual*
        // channel, rather than the centre of the bounding sphere (includes branches).
        constexpr int segment = 3;
        const auto& a = bolt.Start[segment];
        const auto& b = bolt.End[segment];
        const double height = double(bolt.Start[0].y) - bolt.End[Science::WeatherLightning::TrunkSegments - 1].y;
        const float power = 2.4f * (.75f * bolt.Signal.y + .65f * bolt.Signal.z);
        if (!(height >= 10 && height <= 25000 && power > .002f && std::isfinite(power)))
        {
            return false;
        }
        const double scale = 1. / metresPerUnit;
        Point next{static_cast<float>(cameraX + (double(a.x) + b.x) * .5 * scale),
                   static_cast<float>(cameraY + (double(a.y) + b.y) * .5 * scale),
                   static_cast<float>(cameraZ + (double(a.z) + b.z) * .5 * scale),
                   static_cast<float>(std::clamp(height * 3.6, 300., 7500.) * scale), power};
        if (!std::isfinite(next.x) || !std::isfinite(next.y) || !std::isfinite(next.z) ||
            !std::isfinite(next.range) || next.range <= 0)
        {
            return false;
        }
        result = next;
        return true;
    }
}
