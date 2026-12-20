#pragma once

#include "planetframe.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace UnifiedField::PlanetHorizon
{
    enum class Visibility { Keep, Occluded };

    namespace Detail
    {
        inline Vec3 Rescale(Vec3 v, double scale) noexcept
        {
            return {v.x / scale, v.y / scale, v.z / scale};
        }

        inline double Along(Vec3 t, Vec3 axis) noexcept
        {
            return std::fma(t.x, axis.x, std::fma(t.y, axis.y, t.z * axis.z));
        }

        inline double Sideways(Vec3 t, Vec3 axis) noexcept
        {
            return std::hypot(std::fma(t.y, axis.z, -t.z * axis.y),
                              std::fma(t.z, axis.x, -t.x * axis.z),
                              std::fma(t.x, axis.y, -t.y * axis.x));
        }
    }

    // A guaranteed opaque sphere centered at the planet centre, not the
    // maximum terrain radius, cloud radius, or an approximate bounding shell.
    // If a cave or other opening reaches below solidInnerRadius, the caller
    // must reduce that radius or omit this cull. A Keep result is not a claim
    // of visibility. Inputs and output conservatism assume IEEE double math.
    inline Visibility Classify(Vec3 cameraFromCentre, Vec3 boundCentreFromCentre, double solidInnerRadius,
                               double boundRadius) noexcept
    {
        if (!UnifiedField::Detail::Finite(cameraFromCentre) || !UnifiedField::Detail::Finite(boundCentreFromCentre) ||
            !std::isfinite(solidInnerRadius) || !(solidInnerRadius > 0.0) ||
            !std::isfinite(boundRadius) || boundRadius < 0.0)
            return Visibility::Keep;

        // Normalize before projection and products to avoid giant-space
        // overflow. The guard is in units of the largest input magnitude;
        // it intentionally sacrifices culling if the scene exceeds precision.
        const double scale = (std::max)({std::abs(cameraFromCentre.x), std::abs(cameraFromCentre.y),
                                         std::abs(cameraFromCentre.z), std::abs(boundCentreFromCentre.x),
                                         std::abs(boundCentreFromCentre.y), std::abs(boundCentreFromCentre.z),
                                         solidInnerRadius, boundRadius});
        const Vec3 c = Detail::Rescale(cameraFromCentre, scale);
        const Vec3 t = Detail::Rescale(boundCentreFromCentre, scale);
        const double core = solidInnerRadius / scale;
        const double bound = boundRadius / scale;
        const double d = std::hypot(c.x, c.y, c.z);
        constexpr double guard = 128.0 * std::numeric_limits<double>::epsilon();
        if (!(d > core + guard))
            return Visibility::Keep;
        const Vec3 axis = Detail::Rescale(c, d);
        const double projectionHi = Detail::Along(t, axis) + guard;
        const double perpendicularHi = Detail::Sideways(t, axis) + guard;

        // Axis points from the planet to the observer. The ring of camera
        // tangencies is at a centre-relative axis projection R² / d = R*s.
        // Keeping the entire bound behind that plane ensures the first ray
        // intersection comes before every target point inside the cone.
        const double s = core / d;
        const double sLo = (std::max)(0.0, s - guard);
        const double sHi = (std::min)(1.0, s + guard);
        if (!(projectionHi + bound + guard < core * sLo - guard))
            return Visibility::Keep;

        // The signed minimum distance to the cone side (positive inside) is
        // R - projection*sin(theta) - perpendicular*cos(theta). Rewriting
        // d*sin(theta) as R avoids subtracting distant world coordinates.
        // Bound cosine from below-bounded sine to avoid optimistic cancellation
        // near a ground-level camera. The sign of projection chooses which
        // sine endpoint bounds the product from above.
        const double cosineHi = std::sqrt((std::max)(0.0, std::fma(-sLo, sLo, 1.0))) + guard;
        const double projectionTermHi = projectionHi * (projectionHi >= 0.0 ? sHi : sLo);
        const double coneGap = core - projectionTermHi - perpendicularHi * cosineHi;
        return coneGap > bound + 4.0 * guard ? Visibility::Occluded : Visibility::Keep;
    }

    inline Visibility Classify(PlanetField::Lattice lattice, PlanetFrame::Position camera,
                               PlanetFrame::Position planetCentre, PlanetFrame::Position boundCentre,
                               double solidInnerRadius, double boundRadius) noexcept
    {
        Vec3 cam, target;
        if (PlanetFrame::Difference(lattice, camera, planetCentre, cam) != PlanetFrame::Status::Ok ||
            PlanetFrame::Difference(lattice, boundCentre, planetCentre, target) != PlanetFrame::Status::Ok)
            return Visibility::Keep;
        return Classify(cam, target, solidInnerRadius, boundRadius);
    }
}
