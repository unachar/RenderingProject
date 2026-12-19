#pragma once

#include "fieldsurface.h"
#include "planetpreviewgeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

// CPU-only, opaque inner-sphere proxy. It is neither a planet terrain bake
// nor a promise that the true atmospheric or mountain horizon is visible.
namespace UnifiedField::PlanetFarProxy
{
    inline constexpr unsigned MaxSubdivisions=4u;
    inline constexpr std::uint32_t MaxTriangles=20u<<(2u*MaxSubdivisions);
    inline constexpr std::uint32_t MaxVertices=MaxTriangles/2u+2u;
    inline constexpr std::size_t MaxTriangleListBytes=MaxTriangles*3u*12u*sizeof(float); // 720 KiB.
    inline constexpr double InnerRadiusMetres=
        PlanetPreviewGeometry::EarthSurfaceWindow.radius-PlanetPreviewGeometry::EarthSurfaceWindow.maxDisplacement;

    struct Limits
    {
        std::uint32_t maxTriangles=MaxTriangles;
        std::uint32_t maxVertices=MaxVertices;
    };

    struct Aabb
    {
        FieldSurface::Vec3 min{},max{}; // Centre-relative scene units, includes double and float positions.
    };

    struct Result
    {
        FieldSurface::Mesh mesh; // Centre-relative scene units. Apply sceneCentre once, not per vertex.
        Vec3 sceneCentre{};
        Aabb bounds;
        double innerRadiusMetres=0.0;
        // Radial error envelope versus the guaranteed solid inner sphere,
        // measured from the triangle support planes, with a rounding guard.
        double chordEnvelopeMetres=0.0;
        // Radial discrepancy to terrain inside the authored +/-H envelope.
        // Not a screen-space depth guarantee for shallow/tangent rays.
        double reliefEnvelopeMetres=0.0;
    };

    enum class Status { Ok, InvalidInput, LimitExceeded, InvalidGeometry };

    namespace Detail
    {
        using Vertex=FieldSurface::Vertex;
        using Position=FieldSurface::Vec3;
        using Id=std::uint32_t;
        using FieldSurface::detail::dot;
        using FieldSurface::detail::triangleNormal;
        using FieldSurface::detail::unit;

        // Leave room for the future float vertex conversion. The certificate
        // below validates the rounded mesh as well as the original.
        inline constexpr double RoundInwardMetres=2.0;
        inline constexpr double PlaneGuardMetres=0.01;
        inline constexpr double Scale=PlanetPreviewGeometry::MetresPerSceneUnit;

        inline Position Half(Position a,Position b) noexcept
        {
            return {0.5*(a.x+b.x),0.5*(a.y+b.y),0.5*(a.z+b.z)};
        }

        inline Position AsFloat(Position p) noexcept
        {
            return {static_cast<float>(p.x),static_cast<float>(p.y),static_cast<float>(p.z)};
        }

        inline bool Describe(Result& next)
        {
            auto& bounds=next.bounds;
            constexpr auto inf=std::numeric_limits<double>::infinity();
            bounds={{inf,inf,inf},{-inf,-inf,-inf}};
            std::vector<Position> rounded;
            rounded.reserve(next.mesh.vertices.size());
            for (const auto& v:next.mesh.vertices)
            {
                const auto fp=AsFloat(v.position);
                rounded.push_back(fp);
                for (auto p:{v.position,fp})
                {
                    if (!(std::hypot(p.x,p.y,p.z)*Scale<InnerRadiusMetres))
                        return false;
                    bounds.min.x=(std::min)(bounds.min.x,p.x); bounds.max.x=(std::max)(bounds.max.x,p.x);
                    bounds.min.y=(std::min)(bounds.min.y,p.y); bounds.max.y=(std::max)(bounds.max.y,p.y);
                    bounds.min.z=(std::min)(bounds.min.z,p.z); bounds.max.z=(std::max)(bounds.max.z,p.z);
                }
            }

            double nearest=inf;
            for (std::size_t i=0;i!=next.mesh.indices.size();i+=3u)
                for (bool asFloat:{false,true})
                {
                    const auto point=[&](std::size_t j) {
                        const auto id=next.mesh.indices[i+j];
                        return asFloat?rounded[id]:next.mesh.vertices[id].position;
                    };
                    const auto a=point(0),b=point(1),c=point(2);
                    const auto n=triangleNormal(a,b,c);
                    const auto plane=(std::min)({dot(n,a),dot(n,b),dot(n,c)})*Scale;
                    if (!(plane>PlaneGuardMetres && std::isfinite(plane)))
                        return false;
                    nearest=(std::min)(nearest,plane);
                }
            const auto supportLower=nearest-PlaneGuardMetres;
            if (!(supportLower>0.0)) return false;
            // Each outward geodesic face covers its spherical triangle;
            // where a radial ray hits that face, t=d/(u·n) >= d.
            // Thus the least inward support plane bounds every such radius.
            next.chordEnvelopeMetres=std::nextafter(InnerRadiusMetres-supportLower,inf);
            next.reliefEnvelopeMetres=std::nextafter(next.chordEnvelopeMetres+
                2.0*PlanetPreviewGeometry::EarthSurfaceWindow.maxDisplacement,inf);
            return next.chordEnvelopeMetres>0.0&&std::isfinite(next.reliefEnvelopeMetres);
        }
    }

    // Exact endpoint IDs share every subdivided edge. This is the
    // regular geodesic midpoint construction also used for the existing
    // Icosphere primitive, with double, fixed physical scale and a hard cap.
    // No camera-dependent topology, horizon discard, GPU state or runtime
    // hooks. A failure leaves the previous caller result untouched.
    [[nodiscard]] inline Status Build(Result& output,unsigned subdivisions=MaxSubdivisions,Limits limits={})
    {
        if (subdivisions>MaxSubdivisions) return Status::InvalidInput;
        const auto triangles=20u<<(2u*subdivisions);
        const auto vertices=triangles/2u+2u;
        if (triangles>limits.maxTriangles||vertices>limits.maxVertices) return Status::LimitExceeded;

        try
        {
            using namespace Detail;
            const auto phi=(1.0+std::sqrt(5.0))*0.5;
            std::vector<Position> direction{{-1,phi,0},{1,phi,0},{-1,-phi,0},{1,-phi,0},
                {0,-1,phi},{0,1,phi},{0,-1,-phi},{0,1,-phi},{phi,0,-1},{phi,0,1},{-phi,0,-1},{-phi,0,1}};
            direction.reserve(vertices);
            for(auto& d:direction) d=unit(d);
            std::vector<Id> index{0,11,5,0,5,1,0,1,7,0,7,10,0,10,11,
                1,5,9,5,11,4,11,10,2,10,7,6,7,1,8,3,9,4,3,4,2,3,2,6,3,6,8,3,8,9,
                4,9,5,2,4,11,6,2,10,8,6,7,9,8,1};
            for(unsigned level=0;level<subdivisions;++level)
            {
                std::map<std::array<Id,2>,Id> midpoints;
                const auto split=[&](Id a,Id b)
                {
                    const std::array<Id,2> key{(std::min)(a,b),(std::max)(a,b)};
                    const auto inserted=midpoints.emplace(key,static_cast<Id>(direction.size()));
                    if(inserted.second) direction.push_back(unit(Half(direction[a],direction[b])));
                    return inserted.first->second;
                };
                std::vector<Id> next;
                next.reserve(index.size()*4u);
                for(std::size_t i=0;i!=index.size();i+=3u)
                {
                    const auto a=index[i],b=index[i+1u],c=index[i+2u];
                    const auto ab=split(a,b),bc=split(b,c),ca=split(c,a);
                    next.insert(next.end(),{a,ab,ca,b,bc,ab,c,ca,bc,ab,bc,ca});
                }
                index.swap(next);
            }
            if (direction.size()!=vertices||index.size()!=3u*triangles)
                return Status::InvalidGeometry;

            Result next;
            next.sceneCentre=PlanetPreviewGeometry::CentreScene();
            next.innerRadiusMetres=InnerRadiusMetres;
            next.mesh.indices=std::move(index);
            next.mesh.vertices.reserve(vertices);
            constexpr double radiusScene=(InnerRadiusMetres-RoundInwardMetres)/Scale;
            for (const auto d:direction)
                next.mesh.vertices.push_back(Vertex{{d.x*radiusScene,d.y*radiusScene,d.z*radiusScene},d});
            if (!Describe(next)) return Status::InvalidGeometry;
            output=std::move(next);
            return Status::Ok;
        }
        catch(const std::bad_alloc&) {return Status::LimitExceeded;}
        catch(const std::length_error&) {return Status::LimitExceeded;}
    }
}
