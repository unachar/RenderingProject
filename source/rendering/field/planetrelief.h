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

    struct DetailedSample
    {
        double TerrainHeightMetres = 0.0;
        double WaterHeightMetres = 0.0;
        double MountainMask = 0.0;
        double AridMask = 0.0;
        double RiverMask = 0.0;
        double CliffMask = 0.0;
        double ForestSuitability = 0.0;
        bool HasWater = false;
    };

    // Unified planetary geology shared with PlanetChunkStream.hlsl.
    // Produces continents, ocean shelves, tectonic mountain ranges, terraced
    // escarpment cliffs, arid belts, and carved river valleys.
    inline DetailedSample EvaluateDetailed(UnifiedField::Vec3 direction, std::uint32_t seed,
                                           double riverStrength = 1.0, double cliffStrength = 1.0,
                                           double seaLevelOffsetMetres = 0.0) noexcept
    {
        DetailedSample result{};
        using UnifiedField::Vec3;
        if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z))
        {
            result.TerrainHeightMetres = std::numeric_limits<double>::quiet_NaN();
            return result;
        }

        const double maxAxis = (std::max)({std::abs(direction.x), std::abs(direction.y), std::abs(direction.z)});
        if (!(maxAxis > 0.0))
        {
            result.TerrainHeightMetres = std::numeric_limits<double>::quiet_NaN();
            return result;
        }

        const Vec3 scaled{direction.x / maxAxis, direction.y / maxAxis, direction.z / maxAxis};
        const double invLength = 1.0 / std::sqrt(scaled.x * scaled.x + scaled.y * scaled.y + scaled.z * scaled.z);
        const Vec3 unitDir{scaled.x * invLength, scaled.y * invLength, scaled.z * invLength};

        constexpr double warpStrength = 0.23;
        const Vec3 warped{
            unitDir.x + warpStrength * (2.0 * Detail::Noise(unitDir, seed ^ 0x240c1461u, 2.45f, 2) - 1.0),
            unitDir.y + warpStrength * (2.0 * Detail::Noise(unitDir, seed ^ 0x4565c185u, 2.45f, 2) - 1.0),
            unitDir.z + warpStrength * (2.0 * Detail::Noise(unitDir, seed ^ 0x9c35d023u, 2.45f, 2) - 1.0)};

        constexpr double seaThreshold = 0.525;
        const double continental = Detail::Noise(warped, seed ^ 0xf9157a13u, 1.35f, 4);
        const double latitudeBelt = (std::abs(unitDir.y) - 0.36) / 0.24;
        const double aridNoise = Detail::Noise(warped, seed ^ 0x51a7c3d1u, 2.2f, 3);
        const double arid = Detail::Smooth(0.46, 0.78, aridNoise + 0.24 * std::exp(-latitudeBelt * latitudeBelt));
        result.AridMask = arid;

        if (continental <= seaThreshold)
        {
            const double depthRatio = (seaThreshold - continental) / seaThreshold;
            const double shelf = -650.0 * Detail::Smooth(0.0, 0.22, depthRatio);
            const double basin = -4200.0 * Detail::Smooth(0.14, 0.85, depthRatio);
            const double seabedHeight = shelf + basin - 180.0 * depthRatio;

            result.TerrainHeightMetres = seabedHeight;
            result.WaterHeightMetres = seaLevelOffsetMetres;
            result.HasWater = seabedHeight < seaLevelOffsetMetres;
            return result;
        }

        const double landRatio = (continental - seaThreshold) / (1.0 - seaThreshold);
        const double rollingHills = Detail::Noise(warped, seed ^ 0x3b8e1107u, 6.2f, 3);
        const double lowlandBase = 340.0 * std::pow(landRatio, 0.85) + 220.0 * landRatio * rollingHills;

        const double inlandMask = Detail::Smooth(0.015, 0.18, landRatio);
        const double province = Detail::Noise(warped, seed ^ 0x67619f75u, 4.2f, 3, ProcStudio::FractalType::Ridged);
        const double mountainBelt = inlandMask * Detail::Smooth(0.32, 0.78, province);
        result.MountainMask = mountainBelt;

        double height = lowlandBase;

        // Multi-scale mountain ranges & dramatic alpine peaks (matching mote steepness cascade):
        // Covers macro ranges (300 km), massifs (35 km), alpine peaks (6-12 km), and sharp ridges (1.5-3 km)
        // so towering jagged peaks and steep 30-55 degree slopes are clearly visible from ground level.
        const double massifRidge = Detail::Noise(warped, seed ^ 0xb1c333b3u, 22.0f, 4, ProcStudio::FractalType::Ridged);
        const double alpinePeaks = Detail::Noise(warped, seed ^ 0x71e49a2bu, 140.0f, 4, ProcStudio::FractalType::Ridged);
        const double sharpSpurs = Detail::Noise(warped, seed ^ 0x4a29f113u, 680.0f, 4, ProcStudio::FractalType::Ridged);
        const double localCrags = Detail::Noise(warped, seed ^ 0x8f63b721u, 2600.0f, 3, ProcStudio::FractalType::Ridged);

        if (mountainBelt > 0.0)
        {
            const double uplift = 1150.0 * mountainBelt * mountainBelt;
            const double rangeHeight = 3200.0 * mountainBelt * (0.18 + 0.82 * massifRidge * massifRidge);
            const double peakHeight = 1650.0 * mountainBelt * (0.20 + 0.80 * massifRidge) * (alpinePeaks * alpinePeaks);
            const double spurHeight = 520.0 * mountainBelt * Detail::Smooth(0.25, 0.85, alpinePeaks) * sharpSpurs;
            const double cragHeight = 145.0 * mountainBelt * localCrags;
            height += uplift + rangeHeight + peakHeight + spurHeight + cragHeight;
        }

        // Foothills, rolling ridges, and local hills across non-mountainous continents so lowlands are rich.
        const double hillMask = inlandMask * (1.0 - 0.5 * mountainBelt);
        const double foothillWave = Detail::Noise(warped, seed ^ 0x19d5e247u, 110.0f, 3);
        const double localHillWave = Detail::Noise(warped, seed ^ 0x62b8c319u, 560.0f, 3);
        height += hillMask * (320.0 * foothillWave + 135.0 * localHillWave + 55.0 * sharpSpurs);

        // Terraced escarpments, canyon walls, and dramatic cliff faces.
        const double cliffRegion = Detail::Noise(warped, seed ^ 0x91d4f209u, 18.0f, 3);
        const double cliffMask = Detail::Smooth(0.44, 0.74, cliffRegion) * Detail::Smooth(35.0, 2600.0, height) *
                                 (1.0 - 0.45 * Detail::Smooth(3600.0, 5600.0, height));
        const double clampedCliff = std::clamp(cliffStrength, 0.0, 1.5);
        if (cliffMask > 0.0 && clampedCliff > 0.0)
        {
            constexpr double terraceStepMetres = 95.0;
            const double scaledStep = height / terraceStepMetres;
            const double floorStep = std::floor(scaledStep);
            const double fracStep = scaledStep - floorStep;
            const double terraced = (floorStep + Detail::Smooth(0.14, 0.84, fracStep)) * terraceStepMetres;
            height = height + (terraced - height) * (0.62 * cliffMask * clampedCliff);
        }
        result.CliffMask = cliffMask * clampedCliff;

        // Real-scale winding river valleys and mountain streams carved into moist land.
        // Uses 120 / 460 sphere frequencies (~53 km & ~14 km basins -> ~120 m & ~28 m crisp channels).
        const double clampedRiver = std::clamp(riverStrength, 0.0, 1.5);
        const double moisture = 1.0 - 0.82 * arid;
        const double riverZone = Detail::Smooth(6.0, 65.0, height - seaLevelOffsetMetres) *
                                 (1.0 - Detail::Smooth(1850.0, 2900.0, height)) * moisture;
        if (riverZone > 0.0 && clampedRiver > 0.0)
        {
            const double majorChannel = std::abs(Detail::Noise(warped, seed ^ 0x2c4f8a91u, 120.0f, 4) - 0.5) * 2.0;
            const double tribChannel = std::abs(Detail::Noise(warped, seed ^ 0x6e1a3d57u, 460.0f, 3) - 0.5) * 2.0;

            const double majorWidth = 0.032 * clampedRiver;
            const double tribWidth = 0.022 * clampedRiver;
            const double majorRiver = (1.0 - Detail::Smooth(0.0, majorWidth, majorChannel)) * riverZone;
            const double tribRiver = (1.0 - Detail::Smooth(0.0, tribWidth, tribChannel)) * riverZone * 0.80;
            const double riverMask = (std::max)(majorRiver, tribRiver);

            const double majorValley = (1.0 - Detail::Smooth(0.0, majorWidth * 5.0, majorChannel)) * riverZone;
            const double tribValley = (1.0 - Detail::Smooth(0.0, tribWidth * 4.2, tribChannel)) * riverZone * 0.70;
            const double valleyMask = (std::max)(majorValley, tribValley);

            const double preCarveHeight = height;
            const double valleyCarve = valleyMask * (24.0 + 0.20 * (std::min)(preCarveHeight, 1100.0));
            const double channelCarve = riverMask * (12.0 + 22.0 * majorRiver);
            const double carvedHeight = preCarveHeight - valleyCarve - channelCarve;

            result.RiverMask = riverMask;
            if (riverMask > 0.08)
            {
                const double surfaceHeight = (std::max)(seaLevelOffsetMetres,
                                                        preCarveHeight - valleyCarve - 2.6 * riverMask);
                result.WaterHeightMetres = surfaceHeight;
                result.HasWater = true;
            }
            height = carvedHeight;
        }

        if (height < seaLevelOffsetMetres)
        {
            result.WaterHeightMetres = seaLevelOffsetMetres;
            result.HasWater = true;
        }

        const double altitudeAboveSea = height - seaLevelOffsetMetres;
        const double treeline = 2250.0 - 1100.0 * Detail::Smooth(0.55, 0.92, std::abs(unitDir.y));
        const double forestHeightMask = Detail::Smooth(10.0, 55.0, altitudeAboveSea) *
                                        (1.0 - Detail::Smooth(treeline - 450.0, treeline, altitudeAboveSea));
        result.ForestSuitability = forestHeightMask * (1.0 - 0.85 * arid) * (1.0 - result.RiverMask);
        result.TerrainHeightMetres = std::clamp(height, MinHeightMetres, MaxHeightMetres);
        return result;
    }
}
