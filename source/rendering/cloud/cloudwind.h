#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace CloudWind
{
    struct Motion
    {
        double X = 0;
        double Z = 0;
        double Travel = 0;
    };

    struct Direction
    {
        float X = 0;
        float Z = 0;
    };

    inline Direction Advance(Motion& wind, float x, float z, float speed, float deltaTime)
    {
        const double length = std::sqrt(static_cast<double>(x) * x + static_cast<double>(z) * z);
        if (!(length > 0.000001))
        {
            return {};
        }
        const double dt = std::isfinite(deltaTime) ? std::clamp(deltaTime, 0.0f, 1.0f) : 0;
        const Direction direction{static_cast<float>(x / length), static_cast<float>(z / length)};
        const double distance = static_cast<double>(speed) * dt;
        wind.X += direction.X * distance;
        wind.Z += direction.Z * distance;
        wind.Travel += std::abs(distance);
        return direction;
    }

    inline float Phase(double cycles, double period)
    {
        // Fold in double before upload. A centered interval minimizes GPU
        // rounding error in downstream products and sample-coordinate sums.
        return static_cast<float>(std::remainder(cycles, period));
    }

    // The periods below follow the rational multipliers in CloudMedium.hlsli.
    // A one-cycle wrap before multiplying by a noninteger shifts the noise.
    inline std::array<float, 4> ProceduralOffsets(const Motion& wind, float base, float detail)
    {
        // Base UV is read at 1x, .58x and .43x; detail translation only at 1x.
        return {Phase(wind.X * base, 100), Phase(wind.Z * base, 100),
                Phase(wind.X * detail * 1.15, 1), Phase(wind.Z * detail * 1.15, 1)};
    }

    inline std::array<float, 2> Evolution(const Motion& wind, float base, float detail)
    {
        // Combined vertical rates in the two warp samples are
        // -(0.65*0.58 + 0.95) = -1327/1000 and
        // -(0.65*0.43 + 0.55) = -1659/2000. Detail Y uses -17/20.
        return {Phase(wind.Travel * base * 0.85, 2000), Phase(wind.Travel * detail * 0.45, 20)};
    }

    inline std::array<float, 4> SimulationOffsets(double x, double z, double domainWidth, double metersPerUnit,
                                                   float billowScale)
    {
        // Domain coordinates wrap at 1x; billows are sampled at 1x and 2.83x.
        return {Phase(x / domainWidth, 1), Phase(z / domainWidth, 1),
                Phase(x / metersPerUnit * billowScale, 100), Phase(z / metersPerUnit * billowScale, 100)};
    }
}
