#pragma once

#include "planetclosedearth.h"

#include <algorithm>
#include <cmath>
#include <cfenv>
#include <cstdint>
#include <limits>
#include <memory>
#include <vector>

// Optional geometric certificate, not a renderer/cull switch. Applies only
// to this closed triangle list, in opaque mode, at its own centre. Covers the
// original doubles and centre-local IEEE binary32 conversions in round-to-nearest
// mode (same mode required when packing the submitted positions); NOT
// camera-relative repacking, transforms with scale, cuts/caves, tessellation,
// shader displacement or alpha discard. Do not reuse it across revisions.
// For an outward, single-sided raster shell, the camera must be known outside
// that shell; a lower bound on its distance > OuterRadiusMetres() suffices.
// RadiusMetres() alone does not establish this (e.g. underground cameras).
namespace UnifiedField::PlanetClosedHorizon
{
    using Status=PlanetClosedEarth::Status;
    using Request=PlanetClosedEarth::Request;
    inline constexpr std::size_t MaxScratchBytes=3u*PlanetClosedEarth::MaxTriangles*sizeof(std::uint32_t);
    static_assert(PlanetClosedEarth::MaxVertices<32768); // 2 x 15-bit indices plus direction.
    static_assert(sizeof(double)==8 && sizeof(float)==4 && std::numeric_limits<float>::is_iec559 &&
                  std::numeric_limits<double>::is_iec559);

    class Certificate
    {
        struct Data { PlanetClosedEarth::Result geometry; double metres=0.,outerMetres=0.; };
        std::shared_ptr<const Data> data;
        friend Status Build(Certificate&,const Request&,std::size_t);
    public:
        [[nodiscard]] const PlanetClosedEarth::Result* Geometry() const noexcept
        { return data ? &data->geometry : nullptr; }
        [[nodiscard]] double RadiusMetres() const noexcept {return data ? data->metres : 0.;}
        [[nodiscard]] double OuterRadiusMetres() const noexcept {return data ? data->outerMetres : 0.;}
    };

    namespace Detail
    {
        using P=FieldSurface::Vec3;
        inline P Rounded(P p) noexcept {return{float(p.x),float(p.y),float(p.z)};}
        inline double Down(double x) noexcept
        {return std::nextafter(x,-std::numeric_limits<double>::infinity());}
        inline double Up(double x) noexcept
        {return std::nextafter(x,std::numeric_limits<double>::infinity());}

        inline double DotLower(P a,P b) noexcept
        {return Down(Down(Down(a.x*b.x)+Down(a.y*b.y))+Down(a.z*b.z));}
        inline double LengthUpper(P a) noexcept
        {return Up(std::sqrt(Up(Up(Up(a.x*a.x)+Up(a.y*a.y))+Up(a.z*a.z))));}

        // Verify the sign of the exact radial orientation even where direct
        // a.(b x c) suffers cancellation: input magnitudes are bounded by M.
        // Each signed triple product has 2 multiplies and at most 5 additions
        // along its evaluation path. 64 eps M^3 exceeds the absolute error of
        // all six terms (also covers subnormals by a wide margin for this M).
        inline double PlaneLower(P a,P b,P c) noexcept
        {
            constexpr double m=4096.;
            constexpr double guard=64.*std::numeric_limits<double>::epsilon()*m*m*m;
            for(const P v:{a,b,c})
                if(!(std::abs(v.x)<=m && std::abs(v.y)<=m && std::abs(v.z)<=m)) return 0.;
            const double det=Down(FieldSurface::detail::dot(a,FieldSurface::detail::cross(b,c))-guard);
            if(!(det>0.)) return 0.;
            // Each component of the exact edge cross product has two terms,
            // each bounded by 4 M^2 with at most four rounded operations.
            constexpr double crossGuard=64.*std::numeric_limits<double>::epsilon()*m*m;
            const P n=FieldSurface::detail::cross({b.x-a.x,b.y-a.y,b.z-a.z},
                                                  {c.x-a.x,c.y-a.y,c.z-a.z});
            const double upper=LengthUpper({Up(std::abs(n.x)+crossGuard),Up(std::abs(n.y)+crossGuard),
                                            Up(std::abs(n.z)+crossGuard)});
            return Down(det/upper);
        }

        inline std::uint32_t Edge(std::uint32_t a,std::uint32_t b) noexcept
        {return (((std::min)(a,b)<<15)|(std::max)(a,b))<<1 | std::uint32_t(a>b);}

        // A closed oriented triangle cycle with strictly positive radial
        // orientation on every face has nonzero winding about the centre:
        // projected signed solid angles are all positive, and their sum is a
        // multiple of 4 pi. Edge pairing establishes a closed cycle; outward
        // checks reject inward shells and every radial/degenerate triangle.
        // For each face, q is merely a candidate separating direction; it need
        // not be its exact normal. Positive lower bounds on q.p / |q| for all
        // endpoints bound every triangle point by convexity. They even cover
        // all linear deformations between the two stated packing precisions.
        // Winding cannot change anywhere in the resulting open ball.
        inline bool Measure(const FieldSurface::Mesh& mesh,double& result,double& outerResult)
        {
            const auto& idx=mesh.indices;const auto count=mesh.vertices.size();
            if(!count||count>PlanetClosedEarth::MaxVertices||idx.empty()||idx.size()%3||
               idx.size()>3u*PlanetClosedEarth::MaxTriangles) return false;
            std::vector<std::uint32_t> edges;edges.reserve(idx.size());
            double least=std::numeric_limits<double>::infinity(),largest=0.;
            // Convexity of length bounds every point of each triangle by its
            // largest endpoint. Include both packings and round upward.
            for(const auto& v:mesh.vertices)
            {
                const auto p=v.position;
                if(!(std::abs(p.x)<=4096.&&std::abs(p.y)<=4096.&&std::abs(p.z)<=4096.)) return false;
                largest=(std::max)({largest,LengthUpper(p),LengthUpper(Rounded(p))});
            }
            for(std::size_t i=0;i<idx.size();i+=3)
            {
                const auto ia=idx[i],ib=idx[i+1],ic=idx[i+2];
                if(ia>=count||ib>=count||ic>=count||ia==ib||ib==ic||ic==ia) return false;
                const P a=mesh.vertices[ia].position,b=mesh.vertices[ib].position,c=mesh.vertices[ic].position;
                const P x=Rounded(a),y=Rounded(b),z=Rounded(c);
                const double plane=(std::min)(PlaneLower(a,b,c),PlaneLower(x,y,z));
                if(!(plane>0.)) return false;
                least=(std::min)(least,plane);
                const P q=FieldSurface::detail::cross({y.x-x.x,y.y-x.y,y.z-x.z},{z.x-x.x,z.y-x.y,z.z-x.z});
                const double len=LengthUpper(q);
                if(!(len>0.)||!std::isfinite(len)) return false;
                double proj=std::numeric_limits<double>::infinity();
                for(P p:{a,b,c,x,y,z}) proj=(std::min)(proj,DotLower(q,p));
                if(!(proj>0.)) return false;
                least=(std::min)(least,Down(proj/len));
                edges.push_back(Edge(ia,ib));edges.push_back(Edge(ib,ic));edges.push_back(Edge(ic,ia));
            }
            std::sort(edges.begin(),edges.end());
            if(edges.size()%2) return false;
            for(std::size_t i=0;i<edges.size();i+=2)
                if((edges[i]&1u)||edges[i+1]!=edges[i]+1u||(i>0&&edges[i]==edges[i-2])) return false;
            const double r=Down(least*PlanetPreviewGeometry::MetresPerSceneUnit);
            if(!(r>0.)||!std::isfinite(r)) return false;
            const double outer=Up(largest*PlanetPreviewGeometry::MetresPerSceneUnit);
            if(!(outer>=r)||!std::isfinite(outer)) return false;
            result=r;outerResult=outer;return true;
        }
    }

    // The old certificate remains valid on failure. cap limits only the
    // auxiliary packed edge array, not the already bounded cohort or any old
    // certificate retained by the caller. No second relief evaluation.
    [[nodiscard]] inline Status Build(Certificate& out,const Request& q={},std::size_t cap=MaxScratchBytes)
    {
        if(q.coarseCells<1||q.coarseCells>PlanetClosedEarth::MaxCoarseCells||
           static_cast<unsigned>(q.refinedFace)>=6) return Status::InvalidInput;
        const auto n=q.coarseCells;
        if(3u*(18u*n*n+4u*n)>cap/sizeof(std::uint32_t)) return Status::LimitExceeded;
#if defined(__FAST_MATH__) || (defined(_M_FP_FAST) && _M_FP_FAST) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__ > 0)
        (void)out;return Status::InvalidGeometry; // The interval guards require IEEE semantics.
#else
        if(std::fegetround()!=FE_TONEAREST) return Status::InvalidGeometry;
        try
        {
            auto next=std::make_shared<Certificate::Data>();
            const auto status=PlanetClosedEarth::Build(next->geometry,q);
            if(status!=Status::Ok) return status;
            if(!Detail::Measure(next->geometry.mesh,next->metres,next->outerMetres)) return Status::InvalidGeometry;
            out.data=std::move(next);return Status::Ok;
        }
        catch(const std::bad_alloc&){return Status::LimitExceeded;}
        catch(const std::length_error&){return Status::LimitExceeded;}
#endif
    }
}
