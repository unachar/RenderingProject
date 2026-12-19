#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

// Field evaluation, independent of the backing store. All shape lengths and query
// points must use the same metric; scalar and density samples are not distances.
// The physical channels below use SI lengths and explicit units, independent of any storage.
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
        Scalar,
        Temperature, // Absolute kelvin, not a temperature offset or potential temperature.
        Pressure,    // Absolute pascal, not gauge pressure or solver projection potential.
        Moisture,    // Water mass / total mass, kg/kg. Not relative humidity.
        Emission,    // Emitted radiance per metre in one scalar spectral/color channel.
        Extinction,  // Absorption plus out-scattering coefficient in inverse metres.
        Material,    // Discrete ID; the scalar payload is always zero.
        Vector,      // Generic three-component value, with no implied physical unit.
        Velocity     // Metres per second.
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
            case FieldKind::Temperature:
            case FieldKind::Pressure:
            case FieldKind::Emission:
            case FieldKind::Extinction:
                return quality == DistanceQuality::None && value >= 0.0;
            case FieldKind::Moisture:
                return quality == DistanceQuality::None && value >= 0.0 && value <= 1.0;
            case FieldKind::Scalar:
                return quality == DistanceQuality::None;
            case FieldKind::Material:
                return quality == DistanceQuality::None && value == 0.0;
            case FieldKind::Vector:
            case FieldKind::Velocity:
                return false;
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

        static Sample TemperatureKelvin(double absoluteK) noexcept
        {
            return {absoluteK, 0, FieldKind::Temperature, DistanceQuality::None};
        }

        static Sample PressurePascal(double absolutePa) noexcept
        {
            return {absolutePa, 0, FieldKind::Pressure, DistanceQuality::None};
        }

        static Sample MoistureMassFraction(double kgPerKg) noexcept
        {
            return {kgPerKg, 0, FieldKind::Moisture, DistanceQuality::None};
        }

        static Sample EmissionCoefficient(double radiancePerMetre) noexcept
        {
            return {radiancePerMetre, 0, FieldKind::Emission, DistanceQuality::None};
        }

        static Sample ExtinctionPerMetre(double inverseMetres) noexcept
        {
            return {inverseMetres, 0, FieldKind::Extinction, DistanceQuality::None};
        }

        static Sample Material(std::uint32_t id) noexcept
        {
            return {0.0, id, FieldKind::Material, DistanceQuality::None};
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

    // Vector and velocity share representation, but a generic vector is not
    // implicitly metres per second. Neither may be passed to a scalar sampler.
    struct VectorSample
    {
        Vec3 value{std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
        FieldKind kind = FieldKind::Vector;

        bool IsValid() const noexcept
        {
            return (kind == FieldKind::Vector || kind == FieldKind::Velocity) && Detail::Finite(value);
        }

        static VectorSample Vector(Vec3 components) noexcept
        {
            return {components, FieldKind::Vector};
        }

        static VectorSample VelocityMetresPerSecond(Vec3 components) noexcept
        {
            return {components, FieldKind::Velocity};
        }
    };

    // Constant or affine continuous scalar source in planet/chunk-local metres.
    // Gradients use the chosen scalar's units per metre. A query outside that
    // scalar's physical range returns invalid; no silent clamping is applied.
    struct AffineScalarField
    {
        Vec3 origin;
        Sample valueAtOrigin;
        Vec3 gradient;

        Sample SampleAt(Vec3 p) const noexcept
        {
            if (!valueAtOrigin.IsValid())
                return {};
            switch (valueAtOrigin.kind)
            {
            case FieldKind::Density:
            case FieldKind::Scalar:
            case FieldKind::Temperature:
            case FieldKind::Pressure:
            case FieldKind::Moisture:
            case FieldKind::Emission:
            case FieldKind::Extinction:
                break;
            default:
                return {};
            }
            const Vec3 v = Detail::Relative(p, origin);
            if (!Detail::Finite(v) || !Detail::Finite(gradient))
                return {};
            auto result = valueAtOrigin;
            result.value = std::fma(gradient.x, v.x,
                std::fma(gradient.y, v.y, std::fma(gradient.z, v.z, valueAtOrigin.value)));
            return result.IsValid() ? result : Sample{};
        }
    };

    // Analytic, divergence-free flow: uniform translation plus solid-body
    // rotation. All positions are metres and angular velocity is radians/sec.
    struct RigidFlowField
    {
        Vec3 origin;
        Vec3 linearVelocity;
        Vec3 angularVelocity;

        VectorSample SampleAt(Vec3 p) const noexcept
        {
            const Vec3 v = Detail::Relative(p, origin);
            if (!Detail::Finite(v) || !Detail::Finite(linearVelocity) || !Detail::Finite(angularVelocity))
                return {};
            const Vec3 w = angularVelocity;
            const auto result = VectorSample::VelocityMetresPerSecond({
                linearVelocity.x + (w.y * v.z - w.z * v.y),
                linearVelocity.y + (w.z * v.x - w.x * v.z),
                linearVelocity.z + (w.x * v.y - w.y * v.x)});
            return result.IsValid() ? result : VectorSample{};
        }
    };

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
