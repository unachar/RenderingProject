#pragma once

#include "planeterosion.h"
#include "planetfield.h"
#include "planetrelief.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

namespace UnifiedField::PlanetPatchErosion
{
    inline constexpr double MaxDisplacementMetres = PlanetRelief::MaxHeightMetres;
    static_assert(-PlanetRelief::MinHeightMetres <= MaxDisplacementMetres);

    // Gnomonic +X chart on the tangent plane x = referenceRadiusMetres.
    // spacingMetres is the distance between lattice nodes *on that plane*.
    // True distances on the sphere vary with latitude within the chart; this
    // flat-grid erosion model is a local approximation, not a global solver.
    struct Chart
    {
        double referenceRadiusMetres = 6371000.0;
        double spacingMetres = 256.0;
        std::uint32_t seed = 23u;
        std::uint32_t material = 0u;
    };

    struct Tile
    {
        std::int64_t firstU = 0, firstV = 0;
        std::uint32_t samplesU = 2, samplesV = 2;
    };

    enum class Status
    {
        Ok,
        InvalidRequest,
        LimitExceeded,
        InvalidSample,
        InvalidDirection,
        OutOfCoverage,
        SeedMismatch
    };

    class Cache
    {
      public:
        // Immutable after baking; independent tiles must share chart, erosion
        // settings and the same boundary lattice keys. Their requested sample
        // rectangles must overlap by at least one node for a shared edge, and
        // must cover every normal probe as well as corner samples when used by
        // PlanetPatch. Only success replaces an existing cache.
        Status Build(const Chart& chart, const Tile& tile, const PlanetErosion::Settings& settings)
        {
            if (tile.samplesU < 2 || tile.samplesV < 2 ||
                settings.boundary != PlanetErosion::Boundary::Halo ||
                !std::isfinite(chart.referenceRadiusMetres) || !(chart.referenceRadiusMetres > 0) ||
                !std::isfinite(chart.spacingMetres) || !(chart.spacingMetres > 0))
                return Status::InvalidRequest;
            if (tile.samplesU > PlanetErosion::MaxPatchAxis || tile.samplesV > PlanetErosion::MaxPatchAxis ||
                settings.iterations > PlanetErosion::MaxIterations)
                return Status::LimitExceeded;

            const double scale = chart.spacingMetres / chart.referenceRadiusMetres;
            // These limits keep explicit chart keys exactly representable and
            // keep both query and original sampling divisions well conditioned.
            constexpr std::int64_t keyLimit = std::int64_t{1} << 42;
            if (!(scale >= 0x1p-42 && scale <= 1.0) ||
                tile.firstU < -keyLimit || tile.firstU > keyLimit ||
                tile.firstV < -keyLimit || tile.firstV > keyLimit)
                return Status::InvalidRequest;
            const std::int64_t halo = settings.rate > 0.0 ? settings.iterations : 0u;
            const auto inFace = [scale, halo](std::int64_t first, std::uint32_t samples)
            {
                return static_cast<double>(first - halo) * scale >= -1.0 &&
                       static_cast<double>(first + (samples - 1u) + halo) * scale <= 1.0;
            };
            if (!inFace(tile.firstU, tile.samplesU) || !inFace(tile.firstV, tile.samplesV))
                return Status::InvalidRequest;

            PlanetErosion::Result eroded;
            const PlanetErosion::Patch patch{tile.firstU, tile.firstV, tile.samplesU, tile.samplesV, chart.spacingMetres};
            const auto raw = [scale, seed = chart.seed](std::int64_t keyU, std::int64_t keyV)
            {
                return PlanetRelief::EarthLike({1.0, static_cast<double>(keyU) * scale,
                                              static_cast<double>(keyV) * scale}, seed);
            };
            switch (PlanetErosion::Thermal(patch, settings, raw, eroded))
            {
            case PlanetErosion::Status::Ok:
                break;
            case PlanetErosion::Status::InvalidInput:
                return Status::InvalidRequest;
            case PlanetErosion::Status::InvalidSample:
                return Status::InvalidSample;
            case PlanetErosion::Status::LimitExceeded:
                return Status::LimitExceeded;
            }
            // Thermal transport is convex. Retain the original global relief
            // bound explicitly against floating-point roundoff at its limits.
            for (double& height : eroded.heightsMetres)
                height = std::clamp(height, PlanetRelief::MinHeightMetres, PlanetRelief::MaxHeightMetres);
            tile_ = tile;
            scale_ = scale;
            seed_ = chart.seed;
            material_ = chart.material;
            heights_ = std::move(eroded.heightsMetres);
            return Status::Ok;
        }

        Status Lookup(Vec3 direction, std::uint32_t seed, PlanetField::Elevation& out) const noexcept
        {
            if (!Detail::Finite(direction) ||
                (direction.x == 0.0 && direction.y == 0.0 && direction.z == 0.0))
                return Status::InvalidDirection;
            if (heights_.empty())
                return Status::OutOfCoverage;
            if (seed != seed_)
                return Status::SeedMismatch;
            if (!(direction.x > 0.0) || std::abs(direction.y) > direction.x || std::abs(direction.z) > direction.x)
                return Status::OutOfCoverage;

            // Ratios project any finite nonzero vector without normalizing or
            // multiplying huge coordinates by the chart radius.
            AxisSample across, down;
            if (!Locate(direction.y / direction.x, scale_, tile_.firstU, tile_.samplesU, across) ||
                !Locate(direction.z / direction.x, scale_, tile_.firstV, tile_.samplesV, down))
                return Status::OutOfCoverage;
            const std::size_t a = down.localCell * tile_.samplesU + across.localCell;
            const std::size_t b = a + tile_.samplesU;
            const double top = Interpolate(heights_[a], heights_[a + 1], across.fraction);
            const double bottom = Interpolate(heights_[b], heights_[b + 1], across.fraction);
            out = {Interpolate(top, bottom, down.fraction), material_};
            return Status::Ok;
        }

        // HeightSampler adapter for PlanetPatch. Coverage errors must remain
        // errors, not silently turn into un-eroded relief at the tile edge.
        PlanetField::Elevation operator()(Vec3 direction, std::uint32_t seed) const noexcept
        {
            PlanetField::Elevation h;
            if (Lookup(direction, seed, h) != Status::Ok)
                return {std::numeric_limits<double>::quiet_NaN(), 0};
            return h;
        }

      private:
        struct AxisSample
        {
            std::size_t localCell = 0;
            double fraction = 0.0;
        };

        static bool Locate(double projected, double scale, std::int64_t first, std::uint32_t count,
                           AxisSample& out) noexcept
        {
            const auto position = [scale](std::int64_t lattice) { return static_cast<double>(lattice) * scale; };
            const std::int64_t end = first + (count - 1u);
            const double lo = position(first), hi = position(end);
            if (!(projected >= lo && projected <= hi))
                return false;

            // Dividing by non-dyadic scale can round either side of an exact
            // grid node. Bracket by re-projecting canonical integer positions,
            // not by accepting an epsilon outside the permitted chart.
            const auto approx = static_cast<std::int64_t>(std::floor(projected / scale));
            std::int64_t cell = std::clamp(approx, first, end - 1);
            double a = position(cell), b = position(cell + 1);
            if (projected < a)
            {
                b = a;
                --cell;
                a = position(cell);
            }
            else if (projected > b)
            {
                a = b;
                ++cell;
                b = position(cell + 1);
            }
            out = {static_cast<std::size_t>(cell - first), (projected - a) / (b - a)};
            return true;
        }

        static double Interpolate(double a, double b, double t) noexcept
        {
            // Preserve the copied lattice value at either endpoint and keep
            // the interpolation convex even after float addition rounding.
            if (t == 0.0)
                return a;
            if (t == 1.0)
                return b;
            return std::clamp(std::fma(t, b - a, a), (std::min)(a, b), (std::max)(a, b));
        }

        Tile tile_;
        double scale_ = 0.0;
        std::uint32_t seed_ = 0u, material_ = 0u;
        std::vector<double> heights_;
    };
}
