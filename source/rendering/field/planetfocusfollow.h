#pragma once

#include "planetnestedearth.h"

#include <algorithm>
#include <cmath>

namespace UnifiedField::PlanetFocusFollow
{
    enum class Outcome { Keep, Request, Unavailable };

    // This is a portable request decision, not an automatic mesh swap. The caller
    // supplies the most recent accepted target (including a worker request if one
    // is pending). Out-of-face movement must retain the current complete cohort;
    // this policy never crosses a cube face or mutates the request or displayed mesh.
    [[nodiscard]] inline Outcome Poll(const PlanetNestedEarth::Request& target, double faceU, double faceV,
                                      PlanetNestedEarth::Focus& out) noexcept
    {
        using namespace PlanetNestedEarth;
        Focus desired{};
        if (!SnapFocus(target, faceU, faceV, desired))
            return Outcome::Unavailable;
        const double extent = double(target.coarseCells << target.levels);
        Focus validation{};
        if (!SnapFocus(target, target.focus.u / extent, target.focus.v / extent, validation) ||
            validation.u != target.focus.u || validation.v != target.focus.v)
            return Outcome::Unavailable;
        if (desired.u == target.focus.u && desired.v == target.focus.v)
            return Outcome::Keep;

        // A nearest-cell switch at ±2 can oscillate with every tiny camera
        // movement. Keep a one-lattice-unit margin beyond that boundary.
        constexpr double deadband = 3.0;
        const double du = std::abs(faceU * extent - target.focus.u);
        const double dv = std::abs(faceV * extent - target.focus.v);
        if ((std::max)(du,dv) <= deadband)
            return Outcome::Keep;
        out = desired;
        return Outcome::Request;
    }
}
