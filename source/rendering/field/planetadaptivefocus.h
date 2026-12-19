#pragma once

#include "planetadaptivecut.h"
#include "planetadaptivedemo.h"
#include "planetlod.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <new>
#include <optional>
#include <utility>
#include <vector>

// Pure request selection and closed CPU baking for the editor asteroid.
// This does not own a scheduler, render entities, or asynchronous state.
namespace UnifiedField::PlanetAdaptiveFocus
{
    namespace Demo = PlanetAdaptiveDemo;
    namespace Adaptive = PlanetAdaptiveSurface;
    namespace Cut = PlanetAdaptiveCut;

    enum class Sector : unsigned { PositiveX, NegativeX, PositiveY, NegativeY, PositiveZ, NegativeZ };
    enum class Range : unsigned { Far, Near };

    struct Key
    {
        Range range = Range::Far;
        Sector sector = Sector::PositiveZ; // Only canonical sector for Far; no directional refinement.
        bool operator==(Key rhs) const noexcept {return range==rhs.range && sector==rhs.sector;}
        bool operator!=(Key rhs) const noexcept {return !(*this==rhs);}
    };

    struct View
    {
        Vec3 eye{}; // Scene-view camera in the fixed preview object's local coordinates.
        PlanetLod::Perspective lens{};
        bool orthographic = false;
        double orthographicHeight = 0.0;
    };

    enum class Status { Ok, InvalidView, InvalidFocus, InvalidSurface, LimitExceeded };

    inline constexpr std::uint32_t MaxExtraParents = 64;

    struct Limits
    {
        std::uint32_t extraParents = MaxExtraParents;
        Cut::Limits planning{};
        Adaptive::Limits extraction{};
    };

    struct Result
    {
        Adaptive::Result surface;
        Cut::Statistics plan;
        std::uint32_t leaves = 0;
        std::uint32_t authoredParents = 0;
        std::uint32_t extraParents = 0;
    };

    namespace Detail
    {
        inline constexpr double NominalError = 0.032; // Heuristic, not a geometry error certificate.
        inline constexpr PlanetLod::Options Threshold{4.5,0.125};
        inline constexpr double AngularHysteresis = 0.14;

        inline bool Valid(Key key) noexcept
        {
            switch (key.range)
            {
            case Range::Far: return key.sector==Sector::PositiveZ;
            case Range::Near: return static_cast<unsigned>(key.sector)<=static_cast<unsigned>(Sector::NegativeZ);
            }
            return false;
        }

        inline Vec3 Direction(Vec3 p) noexcept
        {
            const auto scale=(std::max)({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
            if (!(scale>0))
                return {};
            p={p.x/scale,p.y/scale,p.z/scale};
            const double d=std::sqrt(p.x*p.x+p.y*p.y+p.z*p.z);
            return {p.x/d,p.y/d,p.z/d};
        }

        inline double Score(Vec3 direction,Sector sector) noexcept
        {
            switch (sector)
            {
            case Sector::PositiveX: return direction.x;
            case Sector::NegativeX: return -direction.x;
            case Sector::PositiveY: return direction.y;
            case Sector::NegativeY: return -direction.y;
            case Sector::PositiveZ: return direction.z;
            case Sector::NegativeZ: return -direction.z;
            }
            return 0;
        }

        inline Sector PickSector(Vec3 eye,std::optional<Key> previous) noexcept
        {
            const auto d=Direction(eye);
            constexpr Sector all[]{Sector::PositiveX,Sector::NegativeX,Sector::PositiveY,Sector::NegativeY,
                                   Sector::PositiveZ,Sector::NegativeZ};
            auto best=Sector::PositiveZ;
            auto merit=Score(d,best);
            for (auto s:all)
            {
                const auto v=Score(d,s);
                if (v>merit)
                {
                    merit=v;
                    best=s;
                }
            }
            if (previous && previous->range==Range::Near &&
                merit<=Score(d,previous->sector)+AngularHysteresis)
                return previous->sector;
            return best;
        }

        inline constexpr unsigned ParentSide = Demo::CoarseSide;
        inline constexpr std::size_t Parents = ParentSide*ParentSide*ParentSide;

        inline std::size_t Index(int x,int y,int z) noexcept
        {
            return (static_cast<std::size_t>(z)*ParentSide+static_cast<std::size_t>(y))*ParentSide+
                   static_cast<std::size_t>(x);
        }

        inline Vec3 ParentCenter(int x,int y,int z) noexcept
        {
            const auto component=[](int n) {
                return static_cast<double>(Demo::MinIndex+n*Demo::CoarseWidth+Demo::CoarseWidth/2)*Demo::FinestSpacing;
            };
            return {component(x),component(y),component(z)};
        }

        struct Rank
        {
            std::size_t index;
            double cost;
        };

        inline Cut::Request CutBounds() noexcept
        {
            const auto r=Demo::Request();
            return {r.min,r.max,{},1,0};
        }
    }

    // Snapshot camera data on the owner thread. Far always has one identity,
    // so merely orbiting far away doesn't repeatedly submit identical geometry.
    // Perspective uses nearest radial distance, per PlanetLod's SSE heuristic.
    // Orthographic magnification, not camera distance, controls Near/Far.
    inline Status Select(View view,std::optional<Key> previous,Key& out) noexcept
    {
        using namespace Detail;
        if (!UnifiedField::Detail::Finite(view.eye) || !view.lens.viewportHeightPixels ||
            (previous && !Valid(*previous)))
            return Status::InvalidView;
        const auto from=previous && previous->range==Range::Near ? PlanetLod::Cut::Refined : PlanetLod::Cut::Coarse;
        PlanetLod::Action action{};
        if (view.orthographic)
        {
            if (!UnifiedField::Detail::PositiveLength(view.orthographicHeight))
                return Status::InvalidView;
            const auto pixels=(NominalError*view.lens.viewportHeightPixels)/view.orthographicHeight;
            if (PlanetLod::Decide(pixels,Threshold,from,action)!=PlanetLod::Status::Ok)
                return Status::InvalidView;
        }
        else
        {
            constexpr PlanetLod::Aabb bounds{{-1.85,-1.75,-1.75},{1.85,1.75,1.75}};
            PlanetLod::Result projected;
            if (PlanetLod::Evaluate(bounds,view.eye,NominalError,view.lens,Threshold,from,projected)!=PlanetLod::Status::Ok)
                return Status::InvalidView;
            action=projected.action;
        }
        const bool near=action==PlanetLod::Action::Split ||
                        (action==PlanetLod::Action::Hold && from==PlanetLod::Cut::Refined);
        out=near ? Key{Range::Near,PickSector(view.eye,previous)} : Key{};
        return Status::Ok;
    }

    // Preserve the authored cave/crater refinement for both ranges, then
    // choose only a bounded number of facing candidate parents in Near.
    // All jobs produce a complete closed mesh; none edits the previous cut
    // in place. Higher-level callers choose if/when to publish a successful result.
    inline Status Bake(Key key,Result& out,Limits limits={})
    {
        using namespace Detail;
        if (!Valid(key))
            return Status::InvalidFocus;
        try
        {
            Result work;
            std::array<bool,Parents> refined{};
            std::vector<Rank> candidates;
            const auto extraCap=(std::min)(limits.extraParents,MaxExtraParents);
            for (int z=0;z!=static_cast<int>(ParentSide);++z)
                for (int y=0;y!=static_cast<int>(ParentSide);++y)
                    for (int x=0;x!=static_cast<int>(ParentSide);++x)
                    {
                        const auto i=Index(x,y,z);
                        const auto p=ParentCenter(x,y,z);
                        refined[i]=Demo::Detail::Refine(p);
                        if (refined[i])
                        {
                            ++work.authoredParents;
                            continue;
                        }
                        if (key.range!=Range::Near || !extraCap)
                            continue;
                        const double alignment=Score(Direction(p),key.sector);
                        if (alignment<0.76)
                            continue;
                        const double distanceProxy=std::abs(Demo::Evaluate(p));
                        if (!std::isfinite(distanceProxy))
                            return Status::InvalidSurface;
                        if (distanceProxy<0.38)
                            candidates.push_back({i,distanceProxy+0.42*(1.0-alignment)});
                    }
            std::sort(candidates.begin(),candidates.end(),[](const Rank& a,const Rank& b){
                return a.cost==b.cost ? a.index<b.index : a.cost<b.cost;
            });
            work.extraParents=static_cast<std::uint32_t>((std::min)(candidates.size(),std::size_t(extraCap)));
            for (std::size_t i=0;i<work.extraParents;++i)
                refined[candidates[i].index]=true;

            Cut::Result planned;
            const auto ready=Cut::Build(CutBounds(),[&](const Cut::Leaf& cell) {
                const auto q=[](std::int64_t n) { return static_cast<int>((n-Demo::MinIndex)/Demo::CoarseWidth); };
                return refined[Index(q(cell.origin.x),q(cell.origin.y),q(cell.origin.z))];
            },planned,limits.planning);
            if (ready!=Cut::Status::Ok)
                return ready==Cut::Status::LimitExceeded ? Status::LimitExceeded : Status::InvalidSurface;
            work.plan=planned.stats;
            work.leaves=static_cast<std::uint32_t>(planned.cells.size());

            limits.extraction.maxTriangles=(std::min)(limits.extraction.maxTriangles,Demo::MaxTriangles);
            const auto status=Adaptive::Extract(Demo::Request(),planned.cells.data(),planned.cells.size(),
                                                Demo::Evaluate,work.surface,limits.extraction);
            if (status!=Adaptive::Status::Ok)
                return status==Adaptive::Status::LimitExceeded ? Status::LimitExceeded : Status::InvalidSurface;
            if (work.surface.mesh.indices.empty())
                return Status::InvalidSurface;
            out=std::move(work);
            return Status::Ok;
        }
        catch (const std::bad_alloc&) {return Status::LimitExceeded;}
    }
}
