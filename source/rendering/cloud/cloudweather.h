#pragma once

#include "cloudsettings.h"

namespace CloudWeather
{
    struct WindSettings
    {
        float X, Z, Speed;
    };

    // A regional driver, not the rain/gust intensity at the eye. It only changes
    // the constants used for this draw: authoring and physical solver inputs survive.
    struct Drive
    {
        bool Active = false;
        float RegionalCoverage = 0.0f;
        WindSettings Downwind{};

        WindSettings Wind(const CloudSettings& manual) const
        {
            return Active ? Downwind : WindSettings{manual.WindX, manual.WindZ, manual.WindSpeed};
        }

        float Coverage(float authored) const
        {
            if (!Active)
                return authored;
            // Default layer tracks the regional cover directly. An empty or suppressed
            // condensation layer stays empty; other layers keep their authored weights.
            const float value = std::clamp(RegionalCoverage * (authored / 0.55f), 0.0f, 1.0f);
            // Round the actual density input, not just the shadow-cache key; the screen,
            // fog, shafts and reflections can never disagree due to weather quantization.
            return std::round(value * 1024.0f) / 1024.0f;
        }

        bool CutsHistory(const Drive& previous) const
        {
            return Active != previous.Active ||
                   (Active && std::abs(RegionalCoverage - previous.RegionalCoverage) > 1.0f / 32.0f);
        }
    };

    inline Drive Resolve(float regionalCoverage, float windX, float windZ, float metersPerUnit)
    {
        if (!std::isfinite(regionalCoverage) || !std::isfinite(windX) || !std::isfinite(windZ) ||
            !std::isfinite(metersPerUnit) || metersPerUnit <= 0.0f)
            return {};
        const float speed = std::hypot(windX, windZ) / metersPerUnit;
        if (!std::isfinite(speed))
            return {};
        return {true, std::clamp(regionalCoverage, 0.0f, 1.0f), {windX, windZ, speed}};
    }
}
