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

// A single closed cohort. Only a centred angular square on one face is
// refined. Each dyadic step replaces the previous 4x4 at the centre with
// 8x8 cells. Keeping an untouched ring between successive boundaries means
// immediate neighbours differ by at most one level. This is an opt-in static
// radial Earth bake, not a camera-following cache, volume cave or water mesh.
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
    struct Request
    {
        unsigned coarseCells=16,levels=8;
        Face focusFace=Face::NegativeZ;
        std::uint32_t seed=PlanetPreviewGeometry::EarthSurfaceWindow.seed;
        Limits limits{};
    };
    struct FaceRange{std::uint32_t firstIndex=0,indexCount=0;};
    struct Result
    {
        FieldSurface::Mesh mesh; // Centre-relative scene units, same convention as PlanetClosedEarth.
        Vec3 sceneCentre{};
        std::array<FaceRange,6> faces{};
        std::array<std::uint32_t,MaxLevels+1> leavesPerLevel{};
    };
    [[nodiscard]] inline Status Build(Result& output,const Request& q={})
    {
        const unsigned n=q.coarseCells,levels=q.levels,focus=static_cast<unsigned>(q.focusFace);
        if(n<8||n>MaxCoarseCells||n%2!=0||levels>MaxLevels||focus>=6) return Status::InvalidInput;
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
            std::map<K,std::uint32_t> ids;
            const auto vertex=[&](const K& key)
            {
                const auto [it,added]=ids.try_emplace(key,static_cast<std::uint32_t>(m.vertices.size()));
                if(added) m.vertices.push_back(PlanetClosedEarth::Detail::Sample(key,q.seed));
                return it->second;
            };
            const auto triangle=[&](const K& a,const K& b,const K& c)
            {
                m.indices.push_back(vertex(a));m.indices.push_back(vertex(b));m.indices.push_back(vertex(c));
            };
            const int extent=static_cast<int>(n<<levels),baseStep=2<<levels;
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
                    const bool insideU=u>=-radius&&u+s<=radius;
                    const bool insideV=v>=-radius&&v+s<=radius;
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
                        if(insideU&&v==radius) seam=0;
                        else if(insideV&&u+s==-radius) seam=1;
                        else if(insideU&&v+s==-radius) seam=2;
                        else if(insideV&&u==radius) seam=3;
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
