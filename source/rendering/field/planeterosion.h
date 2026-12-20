#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

// Thermal transport on one uniformly spaced chart. Not a hydraulic solve,
// cube-face rotation, or mixed-LOD seam treatment.
namespace PlanetErosion
{
    inline constexpr std::uint32_t MaxPatchAxis = 256;
    inline constexpr std::uint32_t MaxIterations = 24;
    inline constexpr double MaxAbsHeightMetres = 1.0e9;

    struct Patch
    {
        std::int64_t x = 0, z = 0; // Absolute lattice keys, not metres.
        std::uint32_t width = 1, depth = 1;
        double spacingMetres = 1.0;
    };

    enum class Boundary { Halo, Closed };
    enum class Status { Ok, InvalidInput, InvalidSample, LimitExceeded };

    struct Settings
    {
        std::uint32_t iterations = 8;
        double talusSlope = 0.58; // Rise/run, not an angle in degrees.
        double rate = 0.1;       // Maximum transfer fraction per edge per iteration.
        Boundary boundary = Boundary::Halo;
    };

    struct Result
    {
        // Row-major within the requested patch, with the halo cropped out.
        std::vector<double> heightsMetres;
        // Positive = net deposited; negative = net exported. An open crop
        // can export or import material through its edges.
        std::vector<double> deltaMetres;
    };

    namespace Detail
    {
        inline double Exchange(double difference, double talus, double rate) noexcept
        {
            // Same symmetric excess-slope transport as Procedural Studio's
            // private ThermalErosion, but in metres and double precision.
            const double excess = std::abs(difference) - talus;
            return excess > 0.0 ? std::copysign(rate * excess, difference) : 0.0;
        }
    }

    // sample(x,z) reads the original immutable height (metres) at an integer
    // chart key. With Halo, adjacent previews must share spacing, settings and
    // the sampler/key origin. Each step reads at most one grid edge away, so
    // padding by exactly iterations keeps all crop samples independent of
    // the artificial outer border. Closed keeps mass within the patch.
    //
    // Four symmetric exchanges sum to zero over a closed lattice (up to
    // rounding). Rate <= 1/4 makes the new height a convex combination of
    // current heights so no artificial extrema are produced.
    // Invalid inputs/samples or exhausted limits leave out unchanged.
    template<class Sample>
    Status Thermal(const Patch& patch, const Settings& settings, Sample&& sample, Result& out)
    {
        if (!patch.width || !patch.depth)
            return Status::InvalidInput;
        if (patch.width > MaxPatchAxis || patch.depth > MaxPatchAxis || settings.iterations > MaxIterations)
            return Status::LimitExceeded;

        if (!std::isfinite(patch.spacingMetres) || !(patch.spacingMetres > 0.0) ||
            !std::isfinite(settings.talusSlope) || settings.talusSlope < 0.0 ||
            !std::isfinite(settings.rate) || settings.rate < 0.0 || settings.rate > 0.25 ||
            (settings.boundary != Boundary::Halo && settings.boundary != Boundary::Closed))
            return Status::InvalidInput;
        const double talus = patch.spacingMetres * settings.talusSlope;
        if (!std::isfinite(talus))
            return Status::InvalidInput;

        const std::uint32_t steps = settings.rate > 0.0 ? settings.iterations : 0u;
        const std::int64_t halo = settings.boundary == Boundary::Halo ? steps : 0u;
        constexpr auto minKey = (std::numeric_limits<std::int64_t>::min)();
        constexpr auto maxKey = (std::numeric_limits<std::int64_t>::max)();
        if (patch.x < minKey + halo || patch.x > maxKey - halo - (patch.width - 1u) ||
            patch.z < minKey + halo || patch.z > maxKey - halo - (patch.depth - 1u))
            return Status::InvalidInput;

        const std::int64_t x0 = patch.x - halo, z0 = patch.z - halo;
        const std::size_t pad = static_cast<std::size_t>(halo);
        const std::size_t width = patch.width + 2 * pad, depth = patch.depth + 2 * pad;
        std::vector<double> heights(width * depth);
        Result result;
        result.deltaMetres.resize(static_cast<std::size_t>(patch.width) * patch.depth);
        for (std::size_t z = 0; z < depth; ++z)
        {
            for (std::size_t x = 0; x < width; ++x)
            {
                const double h = sample(x0 + static_cast<std::int64_t>(x), z0 + static_cast<std::int64_t>(z));
                if (!std::isfinite(h) || std::abs(h) > MaxAbsHeightMetres)
                    return Status::InvalidSample;
                heights[z * width + x] = h;
            }
        }

        for (std::size_t z = 0; z < patch.depth; ++z)
            for (std::size_t x = 0; x < patch.width; ++x)
                result.deltaMetres[z * patch.width + x] = heights[(z + pad) * width + x + pad];

        if (steps)
        {
            std::vector<double> next(heights.size());
            for (std::uint32_t iteration = 0; iteration < steps; ++iteration)
            {
                for (std::size_t z = 0; z < depth; ++z)
                {
                    for (std::size_t x = 0; x < width; ++x)
                    {
                        const std::size_t i = z * width + x;
                        const double h = heights[i];
                        double delta = 0.0;
                        if (x > 0)
                            delta += Detail::Exchange(heights[i - 1] - h, talus, settings.rate);
                        if (x + 1 < width)
                            delta += Detail::Exchange(heights[i + 1] - h, talus, settings.rate);
                        if (z > 0)
                            delta += Detail::Exchange(heights[i - width] - h, talus, settings.rate);
                        if (z + 1 < depth)
                            delta += Detail::Exchange(heights[i + width] - h, talus, settings.rate);
                        next[i] = h + delta;
                    }
                }
                heights.swap(next);
            }
        }
        result.heightsMetres.resize(result.deltaMetres.size());
        for (std::size_t z = 0; z < patch.depth; ++z)
        {
            for (std::size_t x = 0; x < patch.width; ++x)
            {
                const std::size_t outIndex = z * patch.width + x;
                const double final = heights[(z + pad) * width + x + pad];
                result.heightsMetres[outIndex] = final;
                result.deltaMetres[outIndex] = final - result.deltaMetres[outIndex];
            }
        }
        out = std::move(result);
        return Status::Ok;
    }
}
