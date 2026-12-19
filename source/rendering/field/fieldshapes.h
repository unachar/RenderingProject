#pragma once

#include "fieldcore.h"

namespace UnifiedField::Shapes
{
    // A Minkowski sum: outer half extents are innerHalfExtent + radius.
    inline Sample RoundedBox(Vec3 p, Vec3 center, Vec3 innerHalfExtent, double radius,
                             std::uint32_t material = 0) noexcept
    {
        if (!std::isfinite(radius) || radius < 0.0)
            return {};
        auto sample = Box(p, center, innerHalfExtent, material);
        sample.value -= radius;
        return sample;
    }

    // Signed distance to the constant-radius sweep of the closed segment [a,b].
    inline Sample Capsule(Vec3 p, Vec3 a, Vec3 b, double radius, std::uint32_t material = 0) noexcept
    {
        const auto axis = Detail::Relative(b, a);
        const auto v = Detail::Relative(p, a);
        if (!Detail::Finite(axis) || !Detail::Finite(v) || !Detail::PositiveLength(radius))
            return {};
        const double length = std::hypot(axis.x, axis.y, axis.z);
        if (length == 0.0)
            return Sphere(p, a, radius, material);
        if (!std::isfinite(length))
            return {};

        const Vec3 unit{axis.x / length, axis.y / length, axis.z / length};
        const auto along = std::fma(v.x, unit.x, std::fma(v.y, unit.y, v.z * unit.z));
        if (!std::isfinite(along))
            return {};
        if (along <= 0.0)
            return Sphere(p, a, radius, material);
        if (along >= length)
            return Sphere(p, b, radius, material);
        return Detail::Exact(std::hypot(std::fma(-along, unit.x, v.x), std::fma(-along, unit.y, v.y),
                                       std::fma(-along, unit.z, v.z)) - radius, material);
    }

    inline Sample CylinderY(Vec3 p, Vec3 center, double radius, double halfHeight,
                            std::uint32_t material = 0) noexcept
    {
        const auto v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(radius) || !Detail::PositiveLength(halfHeight))
            return {};
        const double side = std::hypot(v.x, v.z) - radius;
        const double cap = std::abs(v.y) - halfHeight;
        return Detail::Exact((std::min)((std::max)(side, cap), 0.0) +
                             std::hypot((std::max)(side, 0.0), (std::max)(cap, 0.0)), material);
    }

    // Capped frustum; either end may be a point. Rotating the cross-section
    // around Y means a nearest boundary point can be chosen at the query's
    // azimuth. Compare the two cap segments and the sloping edge in (r,y).
    inline Sample CappedConeY(Vec3 p, Vec3 center, double halfHeight, double bottomRadius, double topRadius,
                              std::uint32_t material = 0) noexcept
    {
        const auto v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(halfHeight) || !std::isfinite(bottomRadius) ||
            !std::isfinite(topRadius) || bottomRadius < 0.0 || topRadius < 0.0 ||
            (bottomRadius == 0.0 && topRadius == 0.0))
            return {};
        const double h = 2.0 * halfHeight;
        const double dr = topRadius - bottomRadius;
        const double length = std::hypot(dr, h);
        const double r = std::hypot(v.x, v.z);
        if (!Detail::PositiveLength(length) || !std::isfinite(r))
            return {};
        const double yBottom = v.y + halfHeight, yTop = v.y - halfHeight;
        const double bottom = std::hypot((std::max)(r - bottomRadius, 0.0), yBottom);
        const double top = std::hypot((std::max)(r - topRadius, 0.0), yTop);
        const double ur = dr / length, uy = h / length;
        const double qr = r - bottomRadius;
        const double projected = std::fma(qr, ur, yBottom * uy);
        if (!std::isfinite(projected))
            return {};
        const double along = std::clamp(projected, 0.0, length);
        const double side = std::hypot(std::fma(-along, ur, qr), std::fma(-along, uy, yBottom));
        const double magnitude = (std::min)({bottom, top, side});
        const bool betweenCaps = yBottom > 0.0 && yTop < 0.0;
        const double t = std::clamp(yBottom / h, 0.0, 1.0);
        const double localRadius = bottomRadius * (1.0-t) + topRadius * t;
        return Detail::Exact(betweenCaps && r < localRadius ? -magnitude : magnitude, material);
    }

    // Plane through anchor with the signed exterior along the supplied normal.
    inline Sample Plane(Vec3 p, Vec3 anchor, Vec3 outwardNormal, std::uint32_t material = 0) noexcept
    {
        const auto v = Detail::Relative(p, anchor);
        if (!Detail::Finite(v) || !Detail::Finite(outwardNormal))
            return {};
        const double scale = (std::max)({std::abs(outwardNormal.x), std::abs(outwardNormal.y),
                                         std::abs(outwardNormal.z)});
        if (scale == 0.0)
            return {};
        const Vec3 normal{outwardNormal.x / scale, outwardNormal.y / scale, outwardNormal.z / scale};
        const double length = std::hypot(normal.x, normal.y, normal.z);
        return Detail::Exact(std::fma(v.x, normal.x / length,
                                    std::fma(v.y, normal.y / length, v.z * (normal.z / length))), material);
    }

    inline Sample Ellipsoid(Vec3 p, Vec3 center, Vec3 radii, std::uint32_t material = 0) noexcept
    {
        const auto v = Detail::Relative(p, center);
        if (!Detail::Finite(v) || !Detail::PositiveLength(radii.x) ||
            !Detail::PositiveLength(radii.y) || !Detail::PositiveLength(radii.z))
            return {};
        if (radii.x == radii.y && radii.x == radii.z)
            return Sphere(p, center, radii.x, material);
        const auto smallest = (std::min)({radii.x, radii.y, radii.z});
        // A diagonal linear map can shrink any segment by at most its
        // smallest singular value. The mapped sphere bound is not exact.
        const double value = (std::hypot(v.x / radii.x, v.y / radii.y, v.z / radii.z) - 1.0) * smallest;
        return Sample::SignedBound(value, material);
    }

    // An iso-surface to polygonize, not an exact or certified marching distance.
    // frequency is angular spatial frequency (radians per field-space unit).
    inline Sample Gyroid(Vec3 p, Vec3 center, double frequency, double isoValue,
                          std::uint32_t material = 0) noexcept
    {
        const auto v = Detail::Relative(p, center);
        const Vec3 phase{v.x * frequency, v.y * frequency, v.z * frequency};
        if (!Detail::Finite(phase) || !Detail::PositiveLength(frequency) || !std::isfinite(isoValue))
            return {};
        return Sample::Implicit(std::sin(phase.x) * std::cos(phase.y) + std::sin(phase.y) * std::cos(phase.z) +
                                std::sin(phase.z) * std::cos(phase.x) - isoValue, material);
    }

    template<class Evaluate>
    inline Sample Scale(Vec3 p, Vec3 center, Vec3 scale, Evaluate&& evaluate)
    {
        if (!Detail::PositiveLength(scale.x) || !Detail::PositiveLength(scale.y) ||
            !Detail::PositiveLength(scale.z))
            return {};
        const auto v = Detail::Relative(p, center);
        const Vec3 local{v.x / scale.x, v.y / scale.y, v.z / scale.z};
        if (!Detail::Finite(local))
            return {};
        auto sample = evaluate(local);
        if (!sample.IsValid() || sample.kind != FieldKind::SignedSurface)
            return {};
        if (sample.quality == DistanceQuality::None)
            return sample;
        sample.value *= (std::min)({scale.x, scale.y, scale.z});
        if (scale.x != scale.y || scale.x != scale.z)
            sample.quality = DistanceQuality::Conservative;
        return sample;
    }

    // Polynomial smooth CSG. It blends the shape, not the material IDs.
    // Arbitrary signed samplers need not be 1-Lipschitz. An incoming lower
    // bound alone cannot certify the altered zero set.
    inline Sample SmoothUnion(Sample a, Sample b, double radius) noexcept
    {
        if (!Detail::SignedPair(a, b) || !std::isfinite(radius) || radius < 0.0)
            return {};
        if (radius == 0.0)
            return Union(a, b);
        const auto source = a.value <= b.value ? a : b;
        const double difference = std::abs(a.value - b.value);
        const double weight = difference >= radius ? 0.0 : 1.0 - difference / radius;
        return Sample::Implicit(source.value - radius * (0.25 * weight * weight), source.material);
    }

    inline Sample SmoothIntersection(Sample a, Sample b, double radius) noexcept
    {
        a.value = -a.value;
        b.value = -b.value;
        auto result = SmoothUnion(a, b, radius);
        result.value = -result.value;
        return result;
    }

    inline Sample SmoothDifference(Sample a, Sample b, double radius) noexcept
    {
        b.value = -b.value;
        return SmoothIntersection(a, b, radius);
    }

    // Thickness is measured in sample-value units. It equals a metric offset
    // for an exact SDF (on a side where the offset exists). Only an exact SDF
    // gives the 1-Lipschitz bound after taking abs and shifting the isovalue.
    inline Sample IsoShell(Sample sample, double thickness) noexcept
    {
        if (!sample.IsValid() || sample.kind != FieldKind::SignedSurface ||
            !std::isfinite(thickness) || thickness < 0.0)
            return {};
        const auto value = std::abs(sample.value) - thickness;
        return sample.quality == DistanceQuality::Exact ? Sample::SignedBound(value, sample.material)
                                                       : Sample::Implicit(value, sample.material);
    }

    inline Sample Morph(Sample a, Sample b, double t) noexcept
    {
        if (!Detail::SignedPair(a, b) || !std::isfinite(t) || t < 0.0 || t > 1.0)
            return {};
        if (t == 0.0)
            return a;
        if (t == 1.0)
            return b;
        return Sample::Implicit(std::fma(t, b.value, (1.0 - t) * a.value), t <= 0.5 ? a.material : b.material);
    }

    // Displacement supplied by an existing Procedural Studio noise evaluator
    // or any other caller. No guarantee after modifying the level set.
    inline Sample Displace(Sample sample, double displacement) noexcept
    {
        if (!sample.IsValid() || sample.kind != FieldKind::SignedSurface || !std::isfinite(displacement))
            return {};
        return displacement == 0.0 ? sample : Sample::Implicit(sample.value + displacement, sample.material);
    }

    namespace DomainDetail
    {
        inline Sample Signed(Sample sample)
        {
            return sample.IsValid() && sample.kind == FieldKind::SignedSurface ? sample : Sample{};
        }

        template<class Evaluate>
        inline Sample ImplicitAt(Vec3 local, Evaluate& evaluate)
        {
            if (!Detail::Finite(local))
                return {};
            auto result = Signed(evaluate(local));
            result.quality = DistanceQuality::None;
            return result;
        }
    }

    // The caller supplies the value of its coordinate warp at p. A pointwise
    // zero displacement still cannot certify a bound on the whole warp.
    template<class Evaluate>
    inline Sample Warp(Vec3 p, Vec3 offset, Evaluate&& evaluate)
    {
        return DomainDetail::ImplicitAt({p.x+offset.x, p.y+offset.y, p.z+offset.z}, evaluate);
    }

    // Inverse twist map around local Y. The angular rate is radians per unit.
    template<class Evaluate>
    inline Sample TwistY(Vec3 p, double angularRate, Evaluate&& evaluate)
    {
        if (!Detail::Finite(p) || !std::isfinite(angularRate))
            return {};
        if (angularRate == 0.0)
            return DomainDetail::Signed(evaluate(p));
        const double phase = angularRate*p.y;
        if (!std::isfinite(phase))
            return {};
        const double c = std::cos(phase), s = std::sin(phase);
        return DomainDetail::ImplicitAt({std::fma(c,p.x,s*p.z), p.y, std::fma(-s,p.x,c*p.z)}, evaluate);
    }

    // Inverse taper where the XZ scale is positive. Use an evaluation box
    // inside the nonsingular chart rather than crossing the scale-zero plane.
    template<class Evaluate>
    inline Sample TaperY(Vec3 p, double slope, Evaluate&& evaluate)
    {
        if (!Detail::Finite(p) || !std::isfinite(slope))
            return {};
        if (slope == 0.0)
            return DomainDetail::Signed(evaluate(p));
        const double width = std::fma(slope,p.y,1.0);
        if (!Detail::PositiveLength(width))
            return {};
        return DomainDetail::ImplicitAt({p.x/width,p.y,p.z/width}, evaluate);
    }

    // Inverse circular bend. The undeformed X axis follows a positive-Y arc
    // of radius radius around (0,radius). A finite arc limit avoids the branch
    // cut; the chart axis and samples outside the declared chart are invalid.
    template<class Evaluate>
    inline Sample BendXY(Vec3 p, double radius, double maxAngleRadians, Evaluate&& evaluate)
    {
        constexpr double pi = 3.14159265358979323846;
        if (!Detail::Finite(p) || !Detail::PositiveLength(radius) ||
            !(maxAngleRadians > 0.0 && maxAngleRadians < pi))
            return {};
        const double radialY = radius-p.y;
        const double radial = std::hypot(p.x,radialY);
        if (!Detail::PositiveLength(radial))
            return {};
        const double theta = std::atan2(p.x,radialY);
        if (std::abs(theta) > maxAngleRadians)
            return {};
        return DomainDetail::ImplicitAt({radius*theta,radius-radial,p.z}, evaluate);
    }

    // Fold into the half-open interval [-period/2,+period/2). Only fields
    // whose face values agree are continuous across the seams; this adapter
    // promises neither continuity for arbitrary inputs nor a distance bound.
    template<class Evaluate>
    inline Sample RepeatCentered(Vec3 p, Vec3 period, Evaluate&& evaluate)
    {
        if (!Detail::Finite(p) || !Detail::PositiveLength(period.x*0.5) ||
            !Detail::PositiveLength(period.y*0.5) || !Detail::PositiveLength(period.z*0.5))
            return {};
        const auto repeat = [](double value, double width) {
            double local = std::fmod(value,width);
            const double half = width*0.5;
            if (local >= half)
                local -= width;
            else if (local < -half)
                local += width;
            return local;
        };
        return DomainDetail::ImplicitAt({repeat(p.x,period.x),repeat(p.y,period.y),repeat(p.z,period.z)}, evaluate);
    }
}
