#pragma once

#include "fieldsurface.h"
#include "planetfield.h"

#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>

namespace UnifiedField::PlanetPatch
{
    // Initial CPU budget. The normal pass uses 6 scalar evaluations per
    // output vertex in addition to the canonical (cells+1)^3 corner samples.
    inline constexpr std::uint32_t MaxCellsPerAxis = 64;
    inline constexpr std::uint32_t MaxSamples = 65u * 65u * 65u + 6u * 262144u;
    inline constexpr std::int64_t MaxFinestIndex = (std::int64_t{1} << 44) - 1;
    inline constexpr double MinCellSizeMetres = 0x1p-30;
    inline constexpr double MaxCellSizeMetres = 0x1p24;

    struct Request
    {
        PlanetField::Index3 chunk{};
        std::uint32_t cellsPerAxis = 32;
        std::uint32_t lod = 0;
        double finestSpacing = 1.0;       // metres; dyadic power of two
        PlanetField::Index3 phase{};      // shared offset in finest-grid cells
        std::uint32_t maxSamples = MaxSamples;
    };

    struct Result
    {
        Vec3 origin{};                    // planet-local metres, retained in double
        FieldSurface::Mesh mesh;          // displacements from origin; convert only these to float
    };

    enum class Status { Ok, CulledOutside, CulledInside, InvalidRequest, InvalidSample, LimitExceeded };

    namespace Detail
    {
        inline bool ExactIndex(std::int64_t index) noexcept
        {
            return index >= -MaxFinestIndex && index <= MaxFinestIndex;
        }

        inline bool ValidPlanet(const PlanetField::Planet& planet) noexcept
        {
            return UnifiedField::Detail::PositiveLength(planet.radius) &&
                   planet.maxDisplacement >= 0.0 && planet.maxDisplacement < planet.radius &&
                   planet.maxDisplacement <= (std::numeric_limits<double>::max)() - planet.radius;
        }

        inline double Outward(double value, bool upper) noexcept
        {
            const double inf = std::numeric_limits<double>::infinity();
            return std::nextafter(value, upper ? inf : -inf);
        }

        inline double NonNegativeOutward(double value, bool upper) noexcept
        {
            return (std::max)(0.0, Outward(value, upper));
        }

        inline double RadialSquared(Vec3 lo, Vec3 hi, bool upper) noexcept
        {
            const auto axis = [upper](double a, double b)
            {
                const double aa = std::abs(a), bb = std::abs(b);
                const double v = upper ? (std::max)(aa, bb) :
                    a <= 0.0 && b >= 0.0 ? 0.0 : (std::min)(aa, bb);
                return NonNegativeOutward(v * v, upper);
            };
            const double xy = NonNegativeOutward(axis(lo.x, hi.x) + axis(lo.y, hi.y), upper);
            return NonNegativeOutward(xy + axis(lo.z, hi.z), upper);
        }

        inline Status Classify(Vec3 lo, Vec3 hi, const PlanetField::Planet& planet) noexcept
        {
            // Monotone non-negative squared comparisons. Round each operation
            // away from the classification boundary so a tangent or numerically
            // ambiguous AABB is passed through, not silently culled.
            const double outer = Outward(planet.radius + planet.maxDisplacement, true);
            if (RadialSquared(lo, hi, false) > Outward(outer * outer, true))
                return Status::CulledOutside;
            const double inner = NonNegativeOutward(planet.radius - planet.maxDisplacement, false);
            if (RadialSquared(lo, hi, true) < NonNegativeOutward(inner * inner, false))
                return Status::CulledInside;
            return Status::Ok;
        }
    }

    // Produces a bounded CPU surface. Pure heightSampler must obey the planet's
    // global displacement bound, including directions not sampled due to culling.
    // Requests sharing LOD, phase and spacing use the same corner coordinates
    // in double. Non-singular seam gradients use the same central-difference
    // halo. No mixed-LOD stitching or GPU world-placement guarantee is implied.
    // Only on Ok/Culled* is 'out' replaced; errors preserve the previous result.
    template<class HeightSampler>
    Status Build(const PlanetField::Planet& planet, const Request& request, HeightSampler&& heightSampler,
                 Result& out, const FieldSurface::Limits& limits = {})
    {
        const auto cells = request.cellsPerAxis;
        if (!Detail::ValidPlanet(planet) || !cells || cells > MaxCellsPerAxis || (cells & (cells - 1u)) ||
            request.lod >= 52 || !(request.finestSpacing >= MinCellSizeMetres &&
                                  request.finestSpacing <= MaxCellSizeMetres))
            return Status::InvalidRequest;
        int exponent = 0;
        if (std::frexp(request.finestSpacing, &exponent) != 0.5)
            return Status::InvalidRequest;
        const double cellSize = std::ldexp(request.finestSpacing, static_cast<int>(request.lod));
        if (cellSize > MaxCellSizeMetres)
            return Status::InvalidRequest;
        if (request.maxSamples > MaxSamples)
            return Status::LimitExceeded;

        using PlanetField::Index3;
        using PlanetField::Lattice;
        const Index3 phase = request.phase;
        Index3 lo{}, hi{};
        if (!Detail::ExactIndex(phase.x) || !Detail::ExactIndex(phase.y) || !Detail::ExactIndex(phase.z) ||
            !Lattice::ChunkIndex(request.chunk, cells, {}, request.lod, lo) ||
            !Lattice::ChunkIndex(request.chunk, cells, {cells, cells, cells}, request.lod, hi))
            return Status::InvalidRequest;
        // ChunkIndex bounds raw indices to < 2^52, so adding the validated
        // phase cannot overflow int64. The tighter limit below also leaves
        // fractional bits for global mapping of the 1/128-cell normal halo.
        lo = {lo.x + phase.x, lo.y + phase.y, lo.z + phase.z};
        hi = {hi.x + phase.x, hi.y + phase.y, hi.z + phase.z};
        if (!Detail::ExactIndex(lo.x) || !Detail::ExactIndex(lo.y) || !Detail::ExactIndex(lo.z) ||
            !Detail::ExactIndex(hi.x) || !Detail::ExactIndex(hi.y) || !Detail::ExactIndex(hi.z))
            return Status::InvalidRequest;
        const Lattice lattice{request.finestSpacing};
        Result result;
        Vec3 high;
        if (!lattice.Position(lo, result.origin) || !lattice.Position(hi, high))
            return Status::InvalidRequest;

        const Status coverage = Detail::Classify(result.origin, high, planet);
        if (coverage != Status::Ok)
        {
            out = std::move(result);
            return coverage;
        }
        const auto hard = FieldSurface::Limits{};
        const FieldSurface::Limits bounded{(std::min)(limits.maxCells, hard.maxCells),
                                           (std::min)(limits.maxVertices, hard.maxVertices),
                                           (std::min)(limits.maxTriangles, hard.maxTriangles)};
        const std::uint32_t side = cells + 1u;
        if (cells * cells * cells > bounded.maxCells || side * side * side > request.maxSamples)
            return Status::LimitExceeded;

        const double extent = static_cast<double>(cells) * cellSize;
        const FieldSurface::Grid grid{{0.0, 0.0, 0.0}, {extent, extent, extent}, cells, cells, cells};
        std::uint32_t samples = 0;
        bool exhausted = false;
        const auto evaluate = [&](FieldSurface::Vec3 local)
        {
            const double invalid = std::numeric_limits<double>::quiet_NaN();
            if (samples == request.maxSamples)
            {
                exhausted = true;
                return invalid;
            }
            ++samples;
            const Vec3 physical{result.origin.x + local.x, result.origin.y + local.y, result.origin.z + local.z};
            const Sample sample = planet.SampleAt(physical, heightSampler);
            return sample.IsValid() ? sample.value : invalid;
        };
        const auto extracted = FieldSurface::Extract(grid, evaluate, result.mesh, bounded);
        switch (extracted)
        {
        case FieldSurface::Status::Ok:
            out = std::move(result);
            return Status::Ok;
        case FieldSurface::Status::InvalidSample:
            return exhausted ? Status::LimitExceeded : Status::InvalidSample;
        case FieldSurface::Status::LimitExceeded:
            return Status::LimitExceeded;
        case FieldSurface::Status::InvalidGrid:
            return Status::InvalidRequest;
        }
        return Status::InvalidRequest;
    }
}
