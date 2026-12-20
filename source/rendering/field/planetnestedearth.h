#pragma once

#include "planetclosedearth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

// A single closed radial Earth cohort. One bounded, optionally off-centre
// region of a selected cube face is refined. Each step replaces 4x4 cells
// with 8x8 children. A one-cell ring between boundaries guarantees 2:1
// balance. This baker does not implement streaming or cross-face transitions.
namespace UnifiedField::PlanetNestedEarth
{
    using Face=PlanetClosedEarth::Face;
    using Status=PlanetClosedEarth::Status;
    inline constexpr unsigned MaxCoarseCells=32, MaxLevels=12;
    inline constexpr std::uint32_t MaxTriangles=12*MaxCoarseCells*MaxCoarseCells+112*MaxLevels;
    inline constexpr std::uint32_t MaxVertices=MaxTriangles/2+2;
    inline constexpr std::size_t ExpandedVertexBytes=PlanetClosedEarth::ExpandedVertexBytes;
    inline constexpr std::size_t MaxExpandedBytes=3*MaxTriangles*ExpandedVertexBytes;
    struct Limits
    {
        std::uint32_t maxTriangles=MaxTriangles,maxVertices=MaxVertices;
        std::size_t maxExpandedBytes=MaxExpandedBytes;
        std::uint32_t maxReliefSamples=5*MaxVertices;
    };
    // Integer face coordinates in [-extent,+extent], extent=N*2^levels.
    // For levels>0 the finest split's parent grid has four units per cell.
    // The key is canonical across repeated camera requests in the same bin.
    struct Focus { int u=0,v=0; };
    struct Request
    {
        unsigned coarseCells=16,levels=8;
        Face focusFace=Face::NegativeZ;
        std::uint32_t seed=PlanetPreviewGeometry::EarthSurfaceWindow.seed;
        Limits limits{};
        Focus focus{}; // Defaults to the original exact centred topology and triangle order.
    };
    namespace Detail
    {
        inline bool ValidShape(const Request& q) noexcept
        {
            return q.coarseCells>=8 && q.coarseCells<=MaxCoarseCells && q.coarseCells%2==0 &&
                   q.levels<=MaxLevels && static_cast<unsigned>(q.focusFace)<6;
        }
        // Keep a whole unrefined coarse cell between the outer split and face borders.
        inline int SafeExtent(const Request& q) noexcept {return static_cast<int>((q.coarseCells-6)<<q.levels);}
        inline bool ValidFocus(const Request& q) noexcept
        {
            const int lim=SafeExtent(q);
            const auto valid=[&](int x){return q.levels ? x>=-lim&&x<=lim&&x%4==0 : x==0;};
            return valid(q.focus.u)&&valid(q.focus.v);
        }
        inline int ParentCentre(int k,int step) noexcept
        {
            // |k| is bounded by SafeExtent, so neither signed addition nor negation overflows.
            return k>=0?((k+step/2)/step)*step:-(((-k+step/2)/step)*step);
        }
    }

    // Normalized face coordinates for the orientation in PlanetClosedEarth::Detail::Key.
    // Rejects requests outside the supported interior; never misrepresents a clamped
    // location as a camera-following ROI at the rim. Rejection preserves the old key.
    [[nodiscard]] inline bool SnapFocus(const Request& q,double u,double v,Focus& out) noexcept
    {
        if(!Detail::ValidShape(q)||!std::isfinite(u)||!std::isfinite(v))return false;
        const int extent=static_cast<int>(q.coarseCells<<q.levels),lim=Detail::SafeExtent(q);
        const double limit=double(lim)/extent;
        if(std::abs(u)>limit||std::abs(v)>limit)return false;
        const auto snap=[&](double x){return q.levels?4*static_cast<int>(std::round(x*(extent/4.0))):0;};
        out={snap(u),snap(v)};return true;
    }
    [[nodiscard]] inline bool SnapDirection(const Request& q,Vec3 eye,Focus& out) noexcept
    {
        if(!Detail::ValidShape(q)||!UnifiedField::Detail::Finite(eye))return false;
        double w=0,u=0,v=0;
        switch(q.focusFace)
        {
            case Face::PositiveX:w= eye.x;u= eye.y;v= eye.z;break;
            case Face::NegativeX:w=-eye.x;u=-eye.y;v= eye.z;break;
            case Face::PositiveY:w= eye.y;u= eye.z;v= eye.x;break;
            case Face::NegativeY:w=-eye.y;u=-eye.z;v= eye.x;break;
            case Face::PositiveZ:w= eye.z;u= eye.x;v= eye.y;break;
            case Face::NegativeZ:w=-eye.z;u=-eye.x;v= eye.y;break;
        }
        if(!(w>0)||std::abs(u)>w||std::abs(v)>w)return false;
        return SnapFocus(q,u/w,v/w,out);
    }
    using VertexKey=std::array<int,3>;
    static constexpr std::size_t MaxKeyBytes=MaxVertices*sizeof(VertexKey);
    struct FaceRange{std::uint32_t firstIndex=0,indexCount=0;};
    struct Result
    {
        FieldSurface::Mesh mesh; // Centre-relative scene units, same convention as PlanetClosedEarth.
        Vec3 sceneCentre{};
        std::array<FaceRange,6> faces{};
        std::array<std::uint32_t,MaxLevels+1> leavesPerLevel{};
        // Exact cube coordinates at extent=(N<<levels), one per shared vertex.
        // For comparing cohorts at different depths first lift to a common lattice.
        std::vector<VertexKey> vertexKeys;
    };
    [[nodiscard]] inline Status Build(Result& output,const Request& q={})
    {
        const unsigned n=q.coarseCells,levels=q.levels,focus=static_cast<unsigned>(q.focusFace);
        if(!Detail::ValidShape(q)||!Detail::ValidFocus(q)) return Status::InvalidInput;
        // Splitting 16 leaves adds 48 leaves; the 16 adjacent coarse leaves
        // each split one triangle into two to match the fine boundary. On
        // this closed orientable triangular sphere V=F/2+2.
        const std::uint32_t tris=12*n*n+112*levels,vertices=tris/2+2;
        if(tris>q.limits.maxTriangles||vertices>q.limits.maxVertices||
           3*tris*ExpandedVertexBytes>q.limits.maxExpandedBytes||5*vertices>q.limits.maxReliefSamples)
            return Status::LimitExceeded;
        try
        {
            using K=PlanetClosedEarth::Detail::K;
            Result dst;
            dst.sceneCentre=PlanetPreviewGeometry::CentreScene();
            auto& m=dst.mesh;m.vertices.reserve(vertices);m.indices.reserve(3*tris);
            dst.vertexKeys.reserve(vertices);
            std::map<K,std::uint32_t> ids;
            const auto vertex=[&](const K& key)
            {
                const auto [it,added]=ids.try_emplace(key,static_cast<std::uint32_t>(m.vertices.size()));
                if(added)
                {
                    m.vertices.push_back(PlanetClosedEarth::Detail::Sample(key,q.seed));
                    dst.vertexKeys.push_back(key);
                }
                return it->second;
            };
            const auto triangle=[&](const K& a,const K& b,const K& c)
            {
                m.indices.push_back(vertex(a));m.indices.push_back(vertex(b));m.indices.push_back(vertex(c));
            };
            const int extent=static_cast<int>(n<<levels),baseStep=2<<levels;
            // On the next (twice finer) grid each rounded centre differs by at most
            // one new step per axis. Thus its 4x4 square has at least one complete
            // fine cell to spare inside the previous 8x8 island, including at ties.
            std::array<Focus,MaxLevels+1> centres{};
            for(unsigned l=0;l<levels;++l)
            {
                const int step=baseStep>>l;
                centres[l]={Detail::ParentCentre(q.focus.u,step),Detail::ParentCentre(q.focus.v,step)};
            }
            for(unsigned side=0;side<6;++side)
            {
                auto& range=dst.faces[side];range.firstIndex=static_cast<std::uint32_t>(m.indices.size());
                const auto key=[&](int u,int v){return PlanetClosedEarth::Detail::Key(static_cast<Face>(side),extent,u,v);};
                const auto emit=[&](auto&& self,int u,int v,int s,unsigned l)->void
                {
                    const bool candidate=side==focus&&l<levels;
                    const int radius=2*s;
                    // All bounds are exactly aligned since N is even. Half-open
                    // cells retain one unique owner at edges and centre axes.
                    const int x0=centres[l].u-radius,x1=centres[l].u+radius;
                    const int y0=centres[l].v-radius,y1=centres[l].v+radius;
                    const bool insideU=u>=x0&&u+s<=x1;
                    const bool insideV=v>=y0&&v+s<=y1;
                    if(candidate&&insideU&&insideV)
                    {
                        for(int y:{0,s/2})for(int x:{0,s/2}) self(self,u+x,v+y,s/2,l+1);
                        return;
                    }
                    ++dst.leavesPerLevel[l];
                    const std::array<K,4> k{key(u,v),key(u+s,v),key(u+s,v+s),key(u,v+s)};
                    unsigned seam=4;
                    if(candidate)
                    {
                        if(insideU&&v==y1) seam=0;
                        else if(insideV&&u+s==x0) seam=1;
                        else if(insideU&&v+s==y0) seam=2;
                        else if(insideV&&u==x1) seam=3;
                    }
                    if(seam==4)
                    {
                        triangle(k[0],k[1],k[2]);triangle(k[0],k[2],k[3]);
                        return;
                    }
                    const K& a=k[seam];const K& b=k[(seam+1)%4];
                    const K& c=k[(seam+2)%4];const K& d=k[(seam+3)%4];
                    // Midpoint in the cube lattice, not the midpoint of two
                    // world positions. It shares the fine leaf's sampled
                    // Earth elevation, normal and actual vertex index.
                    const K mid{(a[0]+b[0])/2,(a[1]+b[1])/2,(a[2]+b[2])/2};
                    triangle(a,mid,c);triangle(mid,b,c);triangle(a,c,d);
                };
                for(int v=-extent;v<extent;v+=baseStep)for(int u=-extent;u<extent;u+=baseStep)
                    emit(emit,u,v,baseStep,0);
                range.indexCount=static_cast<std::uint32_t>(m.indices.size())-range.firstIndex;
            }
            if(m.indices.size()!=3*tris||m.vertices.size()!=vertices) return Status::InvalidGeometry;
            for(const auto& v:m.vertices)
                if(!FieldSurface::detail::finite(v.position)||!(FieldSurface::detail::dot(v.normal,v.position)>0))
                    return Status::InvalidGeometry;
            output=std::move(dst);
            return Status::Ok;
        }
        catch(const std::bad_alloc&) {return Status::LimitExceeded;}
        catch(const std::length_error&) {return Status::LimitExceeded;}
    }
}
