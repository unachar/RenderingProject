#pragma once

#include "fieldcore.h"
#include "../../procedural/noise.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace PlanetRelief
{
    inline constexpr double MinHeightMetres = -6400.0;
    inline constexpr double MaxHeightMetres = 8200.0;

    namespace Detail
    {
        inline double Smooth(double lo, double hi, double x) noexcept
        {
            const double t = std::clamp((x - lo) / (hi - lo), 0.0, 1.0);
            return t * t * (3.0 - 2.0 * t);
        }

        inline double Noise(UnifiedField::Vec3 p, std::uint32_t seed, float frequency, int octaves,
                            ProcStudio::FractalType fractal = ProcStudio::FractalType::FBm) noexcept
        {
            ProcStudio::NoiseParams params;
            params.Seed = seed;
            params.Frequency = frequency;
            params.Octaves = octaves;
            params.Fractal = fractal;
            params.Lacunarity = 2.04f;
            params.Gain = fractal == ProcStudio::FractalType::Ridged ? 0.48f : 0.5f;
            return ProcStudio::FractalNoise(params, static_cast<float>(p.x), static_cast<float>(p.y),
                                           static_cast<float>(p.z), false);
        }
    }

    // Radial elevation relative to mean sea level, independent of radius and
    // projection. XYZ noise has no longitude seam or pole singularity. Domain
    // warp changes sampling coordinates only, never the radial measurement.
    // Direction may be any finite nonzero vector. Zero/nonfinite returns NaN.
    // This is synthetic relief, not hydraulic erosion or a cave density field.
    inline double EarthLike(UnifiedField::Vec3 direction, std::uint32_t seed) noexcept
    {
        using UnifiedField::Vec3;
        if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z))
            return std::numeric_limits<double>::quiet_NaN();
        const double maxAxis = (std::max)({std::abs(direction.x), std::abs(direction.y), std::abs(direction.z)});
        if (!(maxAxis > 0.0))
            return std::numeric_limits<double>::quiet_NaN();
        const Vec3 scaled{direction.x / maxAxis, direction.y / maxAxis, direction.z / maxAxis};
        const double invLength = 1.0 / std::sqrt(scaled.x * scaled.x + scaled.y * scaled.y + scaled.z * scaled.z);
        const Vec3 d{scaled.x * invLength, scaled.y * invLength, scaled.z * invLength};

        constexpr double warpStrength = 0.23;
        const Vec3 w{
            d.x + warpStrength * (2.0 * Detail::Noise(d, seed ^ 0x240c1461u, 2.45f, 2) - 1.0),
            d.y + warpStrength * (2.0 * Detail::Noise(d, seed ^ 0x4565c185u, 2.45f, 2) - 1.0),
            d.z + warpStrength * (2.0 * Detail::Noise(d, seed ^ 0x9c35d023u, 2.45f, 2) - 1.0)};
        constexpr double sea = 0.535;
        const double continental = Detail::Noise(w, seed ^ 0xf9157a13u, 1.35f, 4);
        if (continental <= sea)
        {
            // Continental shelves grade gently into the ocean basin; skip
            // mountain evaluation for ocean area to keep bake cost down.
            const double depth = (sea - continental) / sea;
            return -3200.0 * depth - 3200.0 * Detail::Smooth(0.04, 0.75, depth);
        }

        const double land = (continental - sea) / (1.0 - sea);
        const double base = 1450.0 * land;
        const double inland = Detail::Smooth(0.025, 0.26, land);
        if (inland == 0.0)
            return base;

        const double province = Detail::Noise(w, seed ^ 0x67619f75u, 3.90f, 3, ProcStudio::FractalType::Ridged);
        const double belt = inland * Detail::Smooth(0.43, 0.85, province);
        if (belt == 0.0)
            return base;

        const double ridge = Detail::Noise(w, seed ^ 0xb1c333b3u, 21.0f, 5, ProcStudio::FractalType::Ridged);
        const double peakRise = 6750.0 * belt * (0.14 + 0.86 * ridge * ridge);
        return base + peakRise;
    }
}
