#pragma once

#include "planetclosedearth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <new>
#include <stdexcept>
#include <vector>

// Deterministic angular quadtree cut of a complete cube sphere. Camera
// direction selects *where*, not how deep, to refine; the caller owns
// altitude/quality policy. Distances use one cube-shell lattice across faces.
namespace UnifiedField::PlanetMultiFaceCut
{
    using Face=PlanetClosedEarth::Face;
    struct Cell { Face face; int u,v,step; unsigned level; };
    enum class Status { Ok, InvalidInput, LimitExceeded };
    inline constexpr unsigned MaxCoarseCells=32, MaxLevels=12;
    inline constexpr std::size_t MaxCells=20000;

    // A cell is [u,u+step] x [v,v+step], based at (-extent,-extent)
    // where extent=coarseCells<<levels. Integer keys agree at face seams.
    // 2:1 edge balance follows from using the same L-infinity metric on all
    // six faces: if a half-size s/2 cell touching an s cell splits, its
    // distance <=s, and the touching point lies within another s/2. Thus the
    // s cell is within 1.5s, strictly inside its own split radius (2s).
    [[nodiscard]] inline Status Build(unsigned coarseCells,unsigned levels,Vec3 direction,
                                      std::vector<Cell>& out,std::size_t cap=MaxCells)
    {
        if(coarseCells==0||coarseCells>MaxCoarseCells||levels>MaxLevels||
           !std::isfinite(direction.x)||!std::isfinite(direction.y)||!std::isfinite(direction.z))
            return Status::InvalidInput;
        const double largest=std::max({std::abs(direction.x),std::abs(direction.y),std::abs(direction.z)});
        if(largest==0.) return Status::InvalidInput;
        const int extent=static_cast<int>(coarseCells<<levels);
        const int step=2<<levels;
        const std::array<double,3> focus{(direction.x/largest)*extent,(direction.y/largest)*extent,(direction.z/largest)*extent};
        const std::size_t limit=std::min(cap,MaxCells);
        std::size_t leafCount=6u*coarseCells*coarseCells;
        if(leafCount>limit) return Status::LimitExceeded;
        try
        {
            std::vector<Cell> result;
            result.reserve(leafCount);
            auto visit=[&](auto&& self,const Cell& c)->bool
            {
                if(c.level<levels)
                {
                    const auto a=PlanetClosedEarth::Detail::Key(c.face,extent,c.u,c.v);
                    const auto b=PlanetClosedEarth::Detail::Key(c.face,extent,c.u+c.step,c.v+c.step);
                    double distance=0.;
                    for(std::size_t i=0;i<focus.size();++i)
                        distance=std::max({distance,std::min(a[i],b[i])-focus[i],focus[i]-std::max(a[i],b[i])});
                    if(distance<=2.*c.step)
                    {
                        // Every split replaces one leaf with four. Reject
                        // before visiting beyond the accepted work/memory cap.
                        if(limit-leafCount<3u) return false;
                        leafCount+=3u;
                        const int h=c.step/2;
                        for(int dy=0;dy<=h;dy+=h) for(int dx=0;dx<=h;dx+=h)
                            if(!self(self,{c.face,c.u+dx,c.v+dy,h,c.level+1u})) return false;
                        return true;
                    }
                }
                result.push_back(c);
                return true;
            };
            for(unsigned f=0;f<6;++f) for(int v=-extent;v<extent;v+=step) for(int u=-extent;u<extent;u+=step)
                if(!visit(visit,{static_cast<Face>(f),u,v,step,0u})) return Status::LimitExceeded;
            out.swap(result);
            return Status::Ok;
        }
        catch(const std::bad_alloc&) { return Status::LimitExceeded; }
        catch(const std::length_error&) { return Status::LimitExceeded; }
    }
}
