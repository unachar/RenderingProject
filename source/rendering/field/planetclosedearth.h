#pragma once

#include "fieldsurface.h"
#include "planetcubefocus.h"
#include "planetpreviewgeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>

// One complete bounded angular cohort, sampled from EarthLike in metres at
// every vertex. A single finer cube face replaces that region in the coarse
// topology; it is NOT drawn on top of an inscribed sphere or a near patch.
// Resolution is appropriate for a distant relief globe, not ground detail.
// No camera, GPU, scene, water, erosion, or streaming policy lives here.
namespace UnifiedField::PlanetClosedEarth
{
    using Face=PlanetCubeFocus::Face;
    inline constexpr unsigned MaxCoarseCells=32u;
    inline constexpr std::uint32_t MaxTriangles=18u*MaxCoarseCells*MaxCoarseCells+4u*MaxCoarseCells;
    inline constexpr std::uint32_t MaxVertices=MaxTriangles/2u+2u;
    // Conventional, expanded PBR mesh (12 floats per submitted vertex).
    // This is a bake-output limit, not a resident GPU measurement.
    inline constexpr std::size_t ExpandedVertexBytes=12u*sizeof(float);
    inline constexpr std::size_t MaxExpandedBytes=3u*MaxTriangles*ExpandedVertexBytes;

    struct Limits
    {
        std::uint32_t maxTriangles=MaxTriangles, maxVertices=MaxVertices;
        std::size_t maxExpandedBytes=MaxExpandedBytes;
        std::uint32_t maxReliefSamples=5u*MaxVertices;
    };

    struct Request
    {
        unsigned coarseCells=16;
        Face refinedFace=Face::NegativeZ;
        std::uint32_t seed=PlanetPreviewGeometry::EarthSurfaceWindow.seed;
        Limits limits{};
    };

    struct FaceRange
    {
        std::uint32_t firstIndex=0, indexCount=0, cellsPerSide=0, transitionCells=0;
    };

    struct Result
    {
        FieldSurface::Mesh mesh; // Centre-relative, in scene units; add sceneCentre exactly once.
        Vec3 sceneCentre{};
        std::array<FaceRange,6> faces{}; // Enum order; includes adjoining strips in coarse face ranges.
    };

    enum class Status { Ok, InvalidInput, LimitExceeded, InvalidGeometry };

    namespace Detail
    {
        using K=std::array<int,3>;
        using P=FieldSurface::Vec3;
        using V=FieldSurface::Vertex;

        // Face frame du x dv points outward on all six faces; neighbouring
        // frames produce identical integer endpoints without a float weld.
        [[nodiscard]] inline K Key(Face face,int n,int u,int v) noexcept
        {
            switch(face)
            {
            case Face::PositiveX: return { n, u,v};
            case Face::NegativeX: return {-n,-u,v};
            case Face::PositiveY: return {v, n, u};
            case Face::NegativeY: return {v,-n,-u};
            case Face::PositiveZ: return { u,v, n};
            case Face::NegativeZ: return {-u,v,-n};
            }
            return {};
        }

        [[nodiscard]] inline V Sample(K key,std::uint32_t seed) noexcept
        {
            using FieldSurface::detail::cross;
            using FieldSurface::detail::unit;
            const P raw{double(key[0]),double(key[1]),double(key[2])};
            const P d=unit(raw);
            auto height=[seed](P p){return PlanetRelief::EarthLike({p.x,p.y,p.z},seed);};
            const double hr=PlanetPreviewGeometry::EarthSurfaceWindow.radius+height(raw);
            const double scale=hr/PlanetPreviewGeometry::MetresPerSceneUnit;
            // Angular centred differences on the *same continuous relief*,
            // independent of which face is selected or how many triangles use
            // the vertex. Thus normals neither split at a seam nor flip at an
            // ROI change on common keys. This estimates the relief normal, not
            // the normal of a possibly much larger linear far-field triangle.
            const P axis=std::abs(d.x)<=std::abs(d.y)&&std::abs(d.x)<=std::abs(d.z)?P{1,0,0}:
                std::abs(d.y)<=std::abs(d.z)?P{0,1,0}:P{0,0,1};
            const P t=unit(cross(axis,d)),b=cross(d,t);
            const auto slope=[&](P tangent)
            {
                constexpr double e=1./16384.;
                return (height({d.x+e*tangent.x,d.y+e*tangent.y,d.z+e*tangent.z})-
                        height({d.x-e*tangent.x,d.y-e*tangent.y,d.z-e*tangent.z}))/(2.*e);
            };
            const double ht=slope(t),hb=slope(b);
            return {{scale*d.x,scale*d.y,scale*d.z},unit({hr*d.x-ht*t.x-hb*b.x,
                hr*d.y-ht*t.y-hb*b.y,hr*d.z-ht*t.z-hb*b.z})};
        }
    }

    // Build wholly into a temporary: invalid input, an allocation failure or
    // a CPU/render-output budget rejection never displaces the old cohort.
    [[nodiscard]] inline Status Build(Result& output,const Request& q={})
    {
        using namespace Detail;
        const auto focus=static_cast<unsigned>(q.refinedFace);
        if(q.coarseCells<1u||q.coarseCells>MaxCoarseCells||focus>=6) return Status::InvalidInput;
        const auto n=q.coarseCells;
        const std::uint32_t f=18u*n*n+4u*n, v=f/2u+2u;
        if(f>q.limits.maxTriangles||v>q.limits.maxVertices||3u*f*ExpandedVertexBytes>q.limits.maxExpandedBytes||
           5u*v>q.limits.maxReliefSamples) return Status::LimitExceeded;
        try
        {
            Result next;
            next.sceneCentre=PlanetPreviewGeometry::CentreScene();
            auto& mesh=next.mesh;
            mesh.vertices.reserve(v);
            mesh.indices.reserve(3u*f);
            std::map<K,std::uint32_t> ids;
            const auto vertex=[&](K key)
            {
                const auto [it,add]=ids.try_emplace(key,static_cast<std::uint32_t>(mesh.vertices.size()));
                if(add) mesh.vertices.push_back(Sample(key,q.seed));
                return it->second;
            };
            const auto tri=[&](K a,K b,K c)
            {
                mesh.indices.push_back(vertex(a));
                mesh.indices.push_back(vertex(b));
                mesh.indices.push_back(vertex(c));
            };
            const int extent=static_cast<int>(n);
            const unsigned axis=focus/2;
            const int facePlane=(focus%2==0)?extent:-extent;
            for(unsigned side=0;side<6;++side)
            {
                auto& range=next.faces[side];
                const bool fine=side==focus;
                range.firstIndex=static_cast<std::uint32_t>(mesh.indices.size());
                range.cellsPerSide=fine?2u*n:n;
                const int step=fine?1:2;
                auto key=[&](int u,int w) {return Key(static_cast<Face>(side),extent,u,w);};
                for(int w=-extent;w<extent;w+=step) for(int u=-extent;u<extent;u+=step)
                {
                    const std::array<K,4> corners{key(u,w),key(u+step,w),key(u+step,w+step),key(u,w+step)};
                    unsigned seam=4;
                    if(!fine && side/2u!=axis)
                        for(unsigned i=0;i<4;++i)
                            if(corners[i][axis]==facePlane && corners[(i+1u)%4u][axis]==facePlane)
                                {seam=i;break;}
                    if(seam==4)
                    {
                        tri(corners[0],corners[1],corners[2]);tri(corners[0],corners[2],corners[3]);
                    }
                    else
                    {
                        const K& a=corners[seam];const K& b=corners[(seam+1u)%4u];
                        const K& c=corners[(seam+2u)%4u];const K& d=corners[(seam+3u)%4u];
                        // Exactly one edge of each adjoining coarse cell
                        // touches the fine face, even at cube corners. Split
                        // its triangle to the actual fine midpoint, not a
                        // chord midpoint with a different sampled elevation.
                        K m{(a[0]+b[0])/2,(a[1]+b[1])/2,(a[2]+b[2])/2};
                        tri(a,m,c);tri(m,b,c);tri(a,c,d);++range.transitionCells;
                    }
                }
                range.indexCount=static_cast<std::uint32_t>(mesh.indices.size())-range.firstIndex;
            }
            if(mesh.vertices.size()!=v||mesh.indices.size()!=3u*f) return Status::InvalidGeometry;
            for(const auto& a:mesh.vertices)
                if(!FieldSurface::detail::finite(a.position)||!(FieldSurface::detail::dot(a.normal,a.position)>0.0))
                    return Status::InvalidGeometry;
            output=std::move(next);
            return Status::Ok;
        }
        catch(const std::bad_alloc&) {return Status::LimitExceeded;}
        catch(const std::length_error&) {return Status::LimitExceeded;}
    }
}
