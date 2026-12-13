#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

namespace Niagara::MatterSpawn
{
    // Serialized in Module::Secondary: channel, zero-rate value, full-rate value, editor preview value.
    using Settings = std::array<float, 4>;
    inline constexpr std::array<Settings, 4> Defaults{{
        {0, 323.15f, 373.15f, 363.15f}, // Temperature (K)
        {1, 0, 1000, 500},             // Net heat flow (W)
        {2, 0, 1, 0.5f},               // Reaction rate (mol/s)
        {3, 0, 1, 0.5f},               // Liquid mass fraction
    }};

    enum class Source { Missing, Scene, Preview };
    struct Input
    {
        Source Origin = Source::Missing;
        std::array<double, Defaults.size()> Values{};
    };

    // Copy only the required numbers, not the simulator's transient species list.
    inline Input FromValues(double temperatureK, double heatFlowW, double reactionRateMolPerS,
                            double massKg, double liquidMassKg)
    {
        const double fraction = massKg > 0 && std::isfinite(massKg) && std::isfinite(liquidMassKg)
                                    ? std::clamp(liquidMassKg / massKg, 0.0, 1.0)
                                    : std::numeric_limits<double>::quiet_NaN();
        return {Source::Scene, {temperatureK, heatFlowW, reactionRateMolPerS, fraction}};
    }

    inline Input Preview() { return {Source::Preview, {}}; }

    inline bool Valid(float maxRate, const Settings& settings)
    {
        const auto [channel, low, high, preview] = settings;
        return std::isfinite(maxRate) && maxRate >= 0 && maxRate <= 1000000 &&
               channel >= 0 && channel < Defaults.size() && std::floor(channel) == channel &&
               std::isfinite(low) && std::isfinite(high) && low < high && std::isfinite(preview) &&
               (channel != 3 || (low >= 0 && high <= 1 && preview >= 0 && preview <= 1));
    }

    inline double Rate(float maxRate, const Settings& settings, const Input& input)
    {
        if (input.Origin == Source::Missing || !Valid(maxRate, settings))
            return 0;
        const auto [channel, low, high, preview] = settings;
        const double signal = input.Origin == Source::Preview ? preview : input.Values[static_cast<std::size_t>(channel)];
        if (!std::isfinite(signal))
            return 0;
        return maxRate * std::clamp((signal - low) / (static_cast<double>(high) - low), 0.0, 1.0);
    }
}
