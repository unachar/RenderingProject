#pragma once

#include "fieldcore.h"

#include <algorithm>
#include <cmath>
#include <optional>

namespace UnifiedField::PlanetCubeFocus
{
    // The paired positive/negative axis order is shared by terrain topology and editor focus.
    enum class Face : unsigned { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };

    namespace Detail
    {
        inline constexpr double AngularHysteresis = 0.14;

        inline Vec3 Direction(Vec3 p) noexcept
        {
            const double scale=(std::max)({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
            if (!(scale>0))
                return {};
            p={p.x/scale,p.y/scale,p.z/scale};
            const double d=std::sqrt(p.x*p.x+p.y*p.y+p.z*p.z);
            return {p.x/d,p.y/d,p.z/d};
        }

        inline double Score(Vec3 direction,Face face) noexcept
        {
            switch (face)
            {
            case Face::PositiveX: return direction.x;
            case Face::NegativeX: return -direction.x;
            case Face::PositiveY: return direction.y;
            case Face::NegativeY: return -direction.y;
            case Face::PositiveZ: return direction.z;
            case Face::NegativeZ: return -direction.z;
            }
            return 0;
        }
    }

    // Camera minus planet centre in the same double-precision frame. Direction
    // (not altitude) controls the face. The previous face wins near a bisector;
    // without history +Z wins ties involving +Z, then the enum order applies.
    // Reject the centre: no direction exists there. Failure leaves out untouched.
    [[nodiscard]] inline bool Select(Vec3 eye,std::optional<Face> previous,Face& out) noexcept
    {
        if (!UnifiedField::Detail::Finite(eye) || (eye.x==0 && eye.y==0 && eye.z==0) ||
            (previous && static_cast<unsigned>(*previous)>static_cast<unsigned>(Face::NegativeZ)))
            return false;

        const Vec3 d=Detail::Direction(eye);
        constexpr Face all[]{Face::PositiveX,Face::NegativeX,Face::PositiveY,Face::NegativeY,
                             Face::PositiveZ,Face::NegativeZ};
        auto best=Face::PositiveZ;
        auto merit=Detail::Score(d,best);
        for (auto s:all)
        {
            const auto v=Detail::Score(d,s);
            if (v>merit) {merit=v; best=s;}
        }
        out=(previous && merit<=Detail::Score(d,*previous)+Detail::AngularHysteresis) ? *previous:best;
        return true;
    }
}
