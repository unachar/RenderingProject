#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace CloudPanoramaHistory
{
    enum class Update { Reuse, Blend, Replace };

    struct SolarSample
    {
        std::array<float, 3> Direction{}; // Normalized world direction.
        std::array<float, 3> Irradiance{}; // Authored RGB, or unattenuated automatic intensity.
        std::uint32_t Source = UINT32_MAX;
        bool Automatic = false;
        bool Valid = false;
    };

    inline bool HasSolarCut(const SolarSample& previous, const SolarSample& current)
    {
        if (!previous.Valid || !current.Valid)
            return false;
        if (previous.Source != current.Source || previous.Automatic != current.Automatic)
            return true;

        float chordSquared = 0.0f;
        float radianceDelta = 0.0f;
        float radianceScale = 0.0f;
        for (unsigned i = 0; i != 3; ++i)
        {
            const float chord = current.Direction[i] - previous.Direction[i];
            chordSquared += chord * chord;
            radianceDelta = (std::max)(radianceDelta, std::abs(current.Irradiance[i] - previous.Irradiance[i]));
            radianceScale = (std::max)(radianceScale, (std::max)(current.Irradiance[i], previous.Irradiance[i]));
        }
        // 4 sin²(0.5° / 2) for unit vectors. Use a chord to avoid float cancellation near 1.
        constexpr float kCutChordSquared = 7.615387e-5f;
        // Ignore harmless low-intensity variation; large authored edits bypass warm history.
        constexpr float kMinimumIrradianceCut = 0.10f;
        constexpr float kRelativeIrradianceCut = 0.25f;
        return chordSquared > kCutChordSquared ||
               radianceDelta > (std::max)(kMinimumIrradianceCut, kRelativeIrradianceCut * radianceScale);
    }

    inline Update Observe(SolarSample& previous, const SolarSample& current, bool history, bool needsClear,
                          unsigned framesSinceUpdate, unsigned updateInterval)
    {
        const bool solarCut = history && HasSolarCut(previous, current);
        // Track observations, not only draws. Slow continuous motion must never reach the
        // discontinuity threshold just because the panorama deliberately skipped a frame.
        previous = current;
        if (!history || needsClear || solarCut)
            return Update::Replace;
        return framesSinceUpdate + 1 < updateInterval ? Update::Reuse : Update::Blend;
    }
}
