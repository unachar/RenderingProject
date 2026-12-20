#pragma once

#include "fieldcore.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace UnifiedField::PlanetMaterial
{
    struct Band
    {
        double lower = 0, upper = 1;
    };

    struct MaterialIds
    {
        std::uint32_t rock = 1, snow = 2, sand = 3, soil = 4;
    };

    struct Settings
    {
        // Cosines from fully exposed rock to fully available surface cover.
        // Default thresholds are about 57 and 26 degrees from local up.
        Band rockDotUp{0.55, 0.90};

        // Snow cover fades out between the two temperature limits. It needs
        // moisture and an exposed surface above the assumed sea level.
        Band snowTemperatureKelvin{261.15, 275.15};
        Band snowMoistureFraction{0.001, 0.012};
        Band snowLandElevationMetres{0, 35};

        // Absolute distance to sea level, plus a separate hot/dry sand term
        // for land. Underwater materials are seabed, not water or sea ice.
        Band shoreDistanceMetres{4, 45};
        Band desertTemperatureKelvin{289.15, 303.15};
        Band desertMoistureFraction{0.003, 0.019};
        MaterialIds materials{};
    };

    struct Inputs
    {
        double elevationMetres = 0; // Signed altitude relative to mean sea level, not an SDF sample.
        double normalDotUp = 1;     // Dot of unit surface normal and local unit outward direction.
        Sample temperature;        // Absolute kelvin (not Celsius or a temperature deviation).
        Sample moisture;           // kg of water per kg of the medium, not relative humidity.
    };

    struct Weights
    {
        double rock = 0, snow = 0, sand = 0, soil = 0;
    };

    struct Result
    {
        Weights weights{};
        Sample material; // Discrete dominant ID; never interpolate this label.
    };

    enum class Status { Ok, InvalidInput, InvalidSettings };

    namespace Detail
    {
        inline bool Valid(Band band, double domainLower, double domainUpper) noexcept
        {
            return band.lower >= domainLower && band.upper <= domainUpper && band.lower < band.upper;
        }

        inline bool Valid(const Settings& settings) noexcept
        {
            constexpr double high = (std::numeric_limits<double>::max)();
            if (!Valid(settings.rockDotUp, -1.0, 1.0) ||
                !Valid(settings.snowTemperatureKelvin, 0.0, high) ||
                !Valid(settings.snowMoistureFraction, 0.0, 1.0) ||
                !Valid(settings.snowLandElevationMetres, 0.0, high) ||
                !Valid(settings.shoreDistanceMetres, 0.0, high) ||
                !Valid(settings.desertTemperatureKelvin, 0.0, high) ||
                !Valid(settings.desertMoistureFraction, 0.0, 1.0))
                return false;

            const auto& ids = settings.materials;
            const std::array<std::uint32_t, 4> material{ids.rock, ids.snow, ids.sand, ids.soil};
            for (std::size_t i = 0; i < material.size(); ++i)
            {
                if (material[i] == 0)
                    return false;
                for (std::size_t j = 0; j < i; ++j)
                    if (material[i] == material[j])
                        return false;
            }
            return true;
        }

        inline double Ramp(Band band, double value) noexcept
        {
            if (value <= band.lower)
                return 0.0;
            if (value >= band.upper)
                return 1.0;
            const double t = (value - band.lower) / (band.upper - band.lower);
            return std::clamp(t * t * (3.0 - 2.0 * t), 0.0, 1.0);
        }
    }

    // A deterministic surface palette heuristic, not a climate model. Sample
    // temperatures/moisture may be simulated, authored or noise-driven; this
    // function does not infer them. Use the continuous weights for blending,
    // and the dominant material for discrete queries. On failure keep 'out'.
    [[nodiscard]] inline Status Evaluate(const Inputs& inputs, const Settings& settings, Result& out) noexcept
    {
        if (!std::isfinite(inputs.elevationMetres) ||
            !(inputs.normalDotUp >= -1.0 && inputs.normalDotUp <= 1.0) ||
            inputs.temperature.kind != FieldKind::Temperature || !inputs.temperature.IsValid() ||
            inputs.moisture.kind != FieldKind::Moisture || !inputs.moisture.IsValid())
            return Status::InvalidInput;
        if (!Detail::Valid(settings))
            return Status::InvalidSettings;

        const double elevation = inputs.elevationMetres;
        const double temperature = inputs.temperature.value;
        const double moisture = inputs.moisture.value;
        const double exposedRock = 1.0 - Detail::Ramp(settings.rockDotUp, inputs.normalDotUp);
        const double snowPotential = (1.0 - Detail::Ramp(settings.snowTemperatureKelvin, temperature)) *
            Detail::Ramp(settings.snowMoistureFraction, moisture) *
            Detail::Ramp(settings.snowLandElevationMetres, elevation);
        const double beach = 1.0 - Detail::Ramp(settings.shoreDistanceMetres, std::abs(elevation));
        const double dryLand = elevation > 0.0 ?
            Detail::Ramp(settings.desertTemperatureKelvin, temperature) *
                (1.0 - Detail::Ramp(settings.desertMoistureFraction, moisture)) : 0.0;
        const double sandPotential = std::clamp(std::fma(1.0 - beach, dryLand, beach), 0.0, 1.0);

        // Consume disjoint fractions in precedence order, leaving soil as
        // the remainder. Each potential can be high without double counting
        // the same surface area.
        Result next;
        auto& w = next.weights;
        w.rock = exposedRock;
        double remaining = 1.0 - w.rock;
        w.snow = remaining * snowPotential;
        remaining -= w.snow;
        w.sand = remaining * sandPotential;
        w.soil = remaining - w.sand;

        const auto& ids = settings.materials;
        std::uint32_t dominant = ids.rock;
        double highest = w.rock;
        const auto choose = [&](double value, std::uint32_t material)
        {
            // Equal weights favor rock, then snow, then sand, then soil.
            if (value > highest)
            {
                highest = value;
                dominant = material;
            }
        };
        choose(w.snow, ids.snow);
        choose(w.sand, ids.sand);
        choose(w.soil, ids.soil);
        next.material = Sample::Material(dominant);
        out = next;
        return Status::Ok;
    }
}
