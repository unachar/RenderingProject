#pragma once

#include "fieldcore.h"

namespace UnifiedField::PlanetField
{
    // Absolute indices in the shared finest-cell lattice, with the origin at
    // the planet center. All chunks must use the same spacing and planet origin.
    struct Index3
    {
        std::int64_t x = 0, y = 0, z = 0;
    };

    struct Lattice
    {
        double spacing = 1.0;

        // Leave a bit of headroom below the double integer precision limit so
        // adjacent indices do not round to the same position at normal spacing.
        static constexpr std::int64_t MaxIndex = (std::int64_t{1} << 52) - 1;

        bool Position(Index3 index, Vec3& out) const noexcept
        {
            if (!UnifiedField::Detail::PositiveLength(spacing) ||
                index.x < -MaxIndex || index.x > MaxIndex ||
                index.y < -MaxIndex || index.y > MaxIndex ||
                index.z < -MaxIndex || index.z > MaxIndex)
                return false;
            const Vec3 local{static_cast<double>(index.x) * spacing,
                             static_cast<double>(index.y) * spacing,
                             static_cast<double>(index.z) * spacing};
            if (!UnifiedField::Detail::Finite(local))
                return false;
            out = local;
            return true;
        }

        // Endpoint i==cells is the next chunk's i==0. LOD n increases the
        // spacing to 2^n finest cells, retaining canonical coincident samples.
        // This alone does not stitch the differing tessellations across LODs.
        static bool ChunkIndex(Index3 chunk, std::uint32_t cellsPerAxis, Index3 local,
                               std::uint32_t lod, Index3& out) noexcept
        {
            if (cellsPerAxis == 0 || lod >= 52)
                return false;
            const std::int64_t stride = std::int64_t{1} << lod;
            const std::int64_t limit = MaxIndex / stride;
            const auto axis = [&](std::int64_t tile, std::int64_t i, std::int64_t& result)
            {
                const std::int64_t cells = cellsPerAxis;
                if (i < 0 || i > cells || tile < -limit / cells - 1 || tile > limit / cells)
                    return false;
                const std::int64_t coordinate = tile * cells + i;
                if (coordinate < -limit || coordinate > limit)
                    return false;
                result = coordinate * stride;
                return true;
            };
            Index3 result;
            if (!axis(chunk.x, local.x, result.x) || !axis(chunk.y, local.y, result.y) ||
                !axis(chunk.z, local.z, result.z))
                return false;
            out = result;
            return true;
        }
    };

    struct Elevation
    {
        double height = 0.0;         // Offset from the reference radius, not an absolute radius.
        std::uint32_t material = 0;  // Surface material of this direction, not an altitude layer.
    };

    namespace Detail
    {
        inline double RadialLength(Vec3 p, Vec3& unitDirection) noexcept
        {
            const double scale = (std::max)({std::abs(p.x), std::abs(p.y), std::abs(p.z)});
            if (scale == 0.0)
            {
                unitDirection = {};
                return 0.0;
            }
            const Vec3 q{p.x / scale, p.y / scale, p.z / scale};
            const double norm = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z);
            unitDirection = {q.x / norm, q.y / norm, q.z / norm};
            return scale * norm;
        }

        inline double Altitude(Vec3 p, double radius, double radialLength) noexcept
        {
            if (!std::isfinite(radialLength))
                return std::numeric_limits<double>::quiet_NaN();

            // Away from the surface the ordinary difference is well conditioned.
            const double naive = radialLength - radius;
            if (std::abs(naive) > 0.001 * radius)
                return naive;

            // Near the surface do not round |p| and only then subtract R. Instead
            // evaluate (p·p - R²) / (|p| + R). The signed squares are accumulated
            // with both the product residuals and compensated additions. The
            // power-of-two rescale avoids overflow/underflow of large/small R².
            int exponent;
            const double r = std::frexp(radius, &exponent);
            const double r2 = r * r;
            double high = -r2;
            double low = -std::fma(r, r, -r2);
            const double coordinates[] = {p.x, p.y, p.z};
            for (const double axis : coordinates)
            {
                const double s = std::scalbn(axis, -exponent);
                const double square = s * s;
                const double sum = high + square;
                low += std::abs(high) >= square ? ((high - sum) + square) : ((square - sum) + high);
                low += std::fma(s, s, -square);
                high = sum;
            }
            return std::scalbn((high + low) / (std::scalbn(radialLength, -exponent) + r), exponent);
        }
    }

    inline double RadialAltitude(Vec3 p, double radius) noexcept
    {
        if (!UnifiedField::Detail::Finite(p) || !UnifiedField::Detail::PositiveLength(radius))
            return std::numeric_limits<double>::quiet_NaN();
        Vec3 direction;
        return Detail::Altitude(p, radius, Detail::RadialLength(p, direction));
    }

    struct Planet
    {
        double radius = 1.0;
        double maxDisplacement = 0.0;
        std::uint32_t seed = 0;
        std::uint32_t coreMaterial = 0;

        // The caller provides a continuous, pure elevation sampler in unit-
        // direction space. World offsets, LOD and chunk ID never reach it.
        // Positive means outside; this radial height residual does not certify
        // Euclidean distance and must not be used as a sphere-tracing step.
        template<class HeightSampler>
        Sample SampleAt(Vec3 p, HeightSampler&& sampler) const
        {
            if (!UnifiedField::Detail::Finite(p) || !UnifiedField::Detail::PositiveLength(radius) ||
                !(maxDisplacement >= 0.0 && maxDisplacement < radius) ||
                maxDisplacement > (std::numeric_limits<double>::max)() - radius)
                return {};
            Vec3 direction;
            const double radialLength = Detail::RadialLength(p, direction);
            if (!std::isfinite(radialLength))
                return {};
            if (radialLength == 0.0)
                return Sample::Implicit(-radius, coreMaterial);
            const Elevation terrain = sampler(direction, seed);
            if (!std::isfinite(terrain.height) || std::abs(terrain.height) > maxDisplacement)
                return {};

            // Angular elevation is undefined at the center. Fade it to zero
            // strictly below the minimum possible terrain radius. This keeps
            // the solid continuous there without changing any surface.
            const double innerRadius = radius - maxDisplacement;
            const double weight = radialLength < innerRadius ? radialLength / innerRadius : 1.0;
            return Sample::Implicit(std::fma(-terrain.height, weight, Detail::Altitude(p, radius, radialLength)),
                                    terrain.material);
        }
    };
}
