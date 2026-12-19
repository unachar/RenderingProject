#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

// Field evaluation, independent of the backing store. All shape lengths and query
// points must use the same metric; scalar and density samples are not distances.
namespace UnifiedField
{
    struct Vec3
    {
        double x = 0.0, y = 0.0, z = 0.0;
    };

    enum class FieldKind : std::uint8_t
    {
        SignedSurface,   // Negative inside; zero on the boundary.
        UnsignedDistance,
        Density,         // Nonnegative, but not necessarily a normalized fraction.
        Scalar
    };

    enum class DistanceQuality : std::uint8_t
    {
        None,
        Conservative, // Magnitude is a lower bound on distance to the zero set.
        Exact
    };

    struct Sample
    {
        double value = std::numeric_limits<double>::quiet_NaN();
        std::uint32_t material = 0;
        FieldKind kind = FieldKind::SignedSurface;
        DistanceQuality quality = DistanceQuality::None;

        bool IsValid() const noexcept
        {
            if (!std::isfinite(value))
                return false;
            const bool distanceQuality = quality == DistanceQuality::None || quality == DistanceQuality::Conservative ||
                                         quality == DistanceQuality::Exact;
            switch (kind)
            {
            case FieldKind::SignedSurface:
                return distanceQuality;
            case FieldKind::UnsignedDistance:
                return value >= 0.0 && distanceQuality;
            case FieldKind::Density:
                return quality == DistanceQuality::None && value >= 0.0;
            case FieldKind::Scalar:
                return quality == DistanceQuality::None;
            }
            return false;
        }

        // A signed interior is not an *exterior* marching step. Density/implicit
        // samples can be meshed at an isovalue, never used as unchecked step lengths.
        // A small *lower* bound is NOT evidence of a hit; that needs an upper
        // bound, a bracketed root, or a separate surface error test.
        bool ExteriorStepBound(double& outDistance) const noexcept
        {
            if (!IsValid() || quality == DistanceQuality::None || value < 0.0)
                return false;
            outDistance = value;
            return true;
        }

        static Sample Implicit(double signedValue, std::uint32_t materialId = 0) noexcept
        {
            return {signedValue, materialId, FieldKind::SignedSurface, DistanceQuality::None};
        }
        // The caller must establish the bound in the query metric before using this factory.
        static Sample SignedBound(double signedDistanceBound, std::uint32_t materialId = 0) noexcept
        {
            return {signedDistanceBound, materialId, FieldKind::SignedSurface, DistanceQuality::Conservative};
        }
        static Sample Unsigned(double distance, DistanceQuality guarantee, std::uint32_t materialId = 0) noexcept
        {
            return {distance, materialId, FieldKind::UnsignedDistance, guarantee};
        }
        static Sample Density(double density, std::uint32_t materialId = 0) noexcept
        {
            return {density, materialId, FieldKind::Density, DistanceQuality::None};
        }
        static Sample Scalar(double scalar, std::uint32_t materialId = 0) noexcept
        {
            return {scalar, materialId, FieldKind::Scalar, DistanceQuality::None};
        }
    };

    namespace Detail
    {
        inline bool Finite(Vec3 v) noexcept
        {
            return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
        }
        inline Vec3 Relative(Vec3 p, Vec3 center) noexcept
        {
            return {p.x - center.x, p.y - center.y, p.z - center.z};
        }
        inline bool PositiveLength(double length) noexcept
        {
            return length > 0.0 && std::isfinite(length);
        }
        inline Sample Exact(double distance, std::uint32_t material) noexcept
        {
            return {distance, material, FieldKind::SignedSurface, DistanceQuality::Exact};
        }
        inline bool SignedPair(const Sample& a, const Sample& b) noexcept
        {
            return a.kind == FieldKind::SignedSurface && b.kind == FieldKind::SignedSurface &&
                   a.IsValid() && b.IsValid();
        }
        inline Sample Composed(Sample selected, DistanceQuality a, DistanceQuality b) noexcept
        {
            // min/max preserve the sign and distance bound, not the exact Euclidean
            // distance. An uncertified child invalidates the bound, even where the
            // certified child supplies this sample's material and value.
            selected.quality = a == DistanceQuality::None || b == DistanceQuality::None
                                   ? DistanceQuality::None
                                   : DistanceQuality::Conservative;
            return selected;
        }
    }

    inline Sample Sphere(Vec3 p, Vec3 center, double radius, std::uint32_t material = 0) noexcept
    {
        const Vec3 v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(radius))
            return {};
        return Detail::Exact(std::hypot(v.x, v.y, v.z) - radius, material);
    }

    // Axis-aligned in the evaluation space. Extents are half sizes, strictly positive.
    inline Sample Box(Vec3 p, Vec3 center, Vec3 halfExtent, std::uint32_t material = 0) noexcept
    {
        const Vec3 v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(halfExtent.x) ||
            !Detail::PositiveLength(halfExtent.y) || !Detail::PositiveLength(halfExtent.z))
            return {};
        const Vec3 q{std::abs(v.x) - halfExtent.x, std::abs(v.y) - halfExtent.y, std::abs(v.z) - halfExtent.z};
        const double largest = (std::max)({q.x, q.y, q.z});
        if (largest <= 0.0)
            return Detail::Exact(largest, material);
        return Detail::Exact(std::hypot((std::max)(q.x, 0.0), (std::max)(q.y, 0.0), (std::max)(q.z, 0.0)),
                             material);
    }

    // Ring/horn torus around local Y. Reject spindle tori rather than advertising
    // an exact distance on their self-overlapping interior.
    inline Sample Torus(Vec3 p, Vec3 center, double majorRadius, double minorRadius,
                        std::uint32_t material = 0) noexcept
    {
        const Vec3 v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(majorRadius) ||
            !Detail::PositiveLength(minorRadius) || majorRadius < minorRadius)
            return {};
        return Detail::Exact(std::hypot(std::hypot(v.x, v.z) - majorRadius, v.y) - minorRadius, material);
    }

    // Pointwise CSG; a touching/coincident zero may be a degenerate sheet rather
    // than a positive-volume solid. Only typed signed fields participate.
    // Ties take A. A difference uses B's material on its exposed cut surface.
    inline Sample Union(Sample a, Sample b) noexcept
    {
        if (!Detail::SignedPair(a, b))
            return {};
        return Detail::Composed(a.value <= b.value ? a : b, a.quality, b.quality);
    }
    inline Sample Intersection(Sample a, Sample b) noexcept
    {
        if (!Detail::SignedPair(a, b))
            return {};
        return Detail::Composed(a.value >= b.value ? a : b, a.quality, b.quality);
    }
    inline Sample Difference(Sample a, Sample b) noexcept
    {
        if (!Detail::SignedPair(a, b))
            return {};
        b.value = -b.value;
        return Detail::Composed(a.value >= b.value ? a : b, a.quality, b.quality);
    }
}
