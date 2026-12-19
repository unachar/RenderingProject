#pragma once

#include "planetangularoverlay.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

// Given the exact angular weights from PlanetAngularOverlay, lift an angular
// sample onto the FLAT rendered input triangle (not the analytic relief).
// Everything is relative to the planet centre, never the camera or scene origin.
// This is a floating-point correspondence for radial, single-valued surfaces;
// it does not certify a camera's visibility, near-plane clipping, silhouette,
// self-occlusion, or a pixel bound over a whole triangle.
namespace UnifiedField::PlanetAngularLift
{
    using Point3 = FieldSurface::Vec3;
    using Face = PlanetNestedEarth::Face;
    using Weights = PlanetAngularOverlay::Weights;
    struct Sample
    {
        Point3 position{}; // centre-relative scene units; add sceneCentre only if needed
        std::array<double,3> barycentric{}; // affine weights on the world-space triangle
        double faceDepth{}; // positive signed face-axis distance, NOT ray length or camera z
    };

    namespace Detail
    {
        // Positive face-axis depth plus that face's two normalized gnomonic coordinates.
        struct Chart { double d{},u{},v{}; };
        inline bool project(Point3 p, Face f, Chart& c) noexcept
        {
            if (!FieldSurface::detail::finite(p)) return false;
            switch(f)
            {
                case Face::PositiveX: c={ p.x, p.y,p.z}; break;
                case Face::NegativeX: c={-p.x,-p.y,p.z}; break;
                case Face::PositiveY: c={ p.y, p.z,p.x}; break;
                case Face::NegativeY: c={-p.y,-p.z,p.x}; break;
                case Face::PositiveZ: c={ p.z, p.x,p.y}; break;
                case Face::NegativeZ: c={-p.z,-p.x,p.y}; break;
                default:return false;
            }
            if (!(c.d>0) || std::abs(c.u)>c.d || std::abs(c.v)>c.d) return false;
            c.u/=c.d;c.v/=c.d;return true;
        }
        inline Point3 unproject(Face f, double u, double v, double d) noexcept
        {
            switch(f)
            {
                case Face::PositiveX:return { d, u*d,v*d};
                case Face::NegativeX:return {-d,-u*d,v*d};
                case Face::PositiveY:return {v*d, d, u*d};
                case Face::NegativeY:return {v*d,-d,-u*d};
                case Face::PositiveZ:return { u*d,v*d, d};
                case Face::NegativeZ:return {-u*d,v*d,-d};
            }
            return {};
        }
        // Validate the rational simplex without summing unchecked signed integers.
        inline bool validWeights(const Weights& w) noexcept
        {
            if(w.den<=0) return false;
            auto left=w.den;
            for(auto n:w.num){ if(n<0 || n>left) return false; left-=n; }
            return left==0;
        }

        inline bool lift(const std::array<Point3,3>& p, const std::array<Chart,3>& c,
                         Face face, const Weights& w, Sample& out) noexcept
        {
            if (!validWeights(w)) return false;
            const double det=(c[1].u-c[0].u)*(c[2].v-c[0].v)-
                             (c[1].v-c[0].v)*(c[2].u-c[0].u);
            if (!(det>0)) return false; // matches the overlay's CCW convention
            Sample s;
            for(unsigned i=0;i<3;++i)
                if(w.num[i]==w.den) {
                    s.position=p[i];s.barycentric[i]=1;s.faceDepth=c[i].d;out=s;return true;
                }
            double nearest=(std::numeric_limits<double>::max)();
            for(unsigned i=0;i<3;++i)
                if(w.num[i]) nearest=(std::min)(nearest,c[i].d);
            // qi = lambda_i * d_min / d_i, alpha_i = qi/sum(q).
            // lambda projects linearly on the unit face. The intersection's signed
            // depth is 1/sum(lambda_i/d_i). Never square a planet-sized position.
            double total=0,u=0,v=0;
            for(unsigned i=0;i<3;++i) {
                if(!w.num[i]) continue;
                const double weight=static_cast<double>(w.num[i])/static_cast<double>(w.den);
                const double q=weight*(nearest/c[i].d);
                // Reject unrepresentable/poorly conditioned reciprocal ranges instead
                // of silently dropping a positive vertex; real planet meshes are well scaled.
                if(!std::isnormal(q)) return false;
                total+=q;s.barycentric[i]=q;
                u+=weight*c[i].u;v+=weight*c[i].v;
            }
            s.faceDepth=nearest/total;
            if(!(s.faceDepth>0) || !std::isfinite(s.faceDepth)) return false;
            for(auto& a:s.barycentric) a/=total;
            s.position=unproject(face,u,v,s.faceDepth);
            if(!FieldSurface::detail::finite(s.position)) return false;
            out=s;return true;
        }
    }

    // The triangle must have positive face depth, CCW chart winding, and lie on
    // the specified cubemap face. On any error the caller's output is unchanged.
    [[nodiscard]] inline bool LiftTriangle(const std::array<Point3,3>& vertices,
        Face face, const Weights& w, Sample& out) noexcept
    {
        std::array<Detail::Chart,3> c{};
        for(unsigned i=0;i<3;++i) if(!Detail::project(vertices[i],face,c[i])) return false;
        return Detail::lift(vertices,c,face,w,out);
    }

    // localTriangle is Piece::oldTriangle or ::newTriangle on the SAME input
    // used to compute w. Reject stale/inconsistent direction keys at its vertices.
    [[nodiscard]] inline bool Lift(const PlanetNestedEarth::Result& mesh, Face face,
        unsigned localTriangle, const Weights& w, Sample& out) noexcept
    {
        if(static_cast<unsigned>(face)>=mesh.faces.size() ||
           mesh.vertexKeys.size()!=mesh.mesh.vertices.size()) return false;
        const auto range=mesh.faces[static_cast<unsigned>(face)];
        if(range.firstIndex%3 || range.indexCount%3 || localTriangle>=range.indexCount/3 ||
           range.firstIndex>mesh.mesh.indices.size() || range.indexCount>mesh.mesh.indices.size()-range.firstIndex)
            return false;
        const auto first=static_cast<std::size_t>(range.firstIndex)+std::size_t(3)*localTriangle;
        constexpr double angularTolerance=32*std::numeric_limits<double>::epsilon();
        std::array<Point3,3> p{};
        std::array<Detail::Chart,3> c{};
        int extent=0;
        for(unsigned i=0;i<3;++i) {
            auto id=mesh.mesh.indices[first+i];
            if(id>=mesh.vertexKeys.size()) return false;
            int n;PlanetAngularOverlay::Point k;
            if(!PlanetAngularOverlay::Detail::faceKey(mesh.vertexKeys[id],face,n,k) || (i && n!=extent)) return false;
            extent=n;p[i]=mesh.mesh.vertices[id].position;
            if(!Detail::project(p[i],face,c[i]) ||
               std::abs(c[i].u-static_cast<double>(k.x)/n)>angularTolerance ||
               std::abs(c[i].v-static_cast<double>(k.y)/n)>angularTolerance) return false;
        }
        return Detail::lift(p,c,face,w,out);
    }
}
