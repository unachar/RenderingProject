// Portable CPU certificate tests; no GPU or scene renderer is selected.
#include "../source/rendering/field/planetclosedhorizon.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <type_traits>

namespace E=UnifiedField::PlanetClosedEarth;
namespace H=UnifiedField::PlanetClosedHorizon;
namespace G=UnifiedField::PlanetPreviewGeometry;
using P=FieldSurface::Vec3;
static unsigned checks=0;
static void Require(bool x,int line){++checks;if(!x){std::fprintf(stderr,"closed horizon failed at %d\n",line);std::exit(1);}}
#define REQUIRE(x) Require(static_cast<bool>(x),__LINE__)

struct RefP { long double x,y,z; };
static RefP Ref(P a,bool fp){if(fp)return{float(a.x),float(a.y),float(a.z)};return{a.x,a.y,a.z};}
static RefP Sub(RefP a,RefP b){return{a.x-b.x,a.y-b.y,a.z-b.z};}
static RefP Cross(RefP a,RefP b){return{a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static long double Dot(RefP a,RefP b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static_assert(std::is_same_v<decltype(std::declval<H::Certificate&>().Geometry()),const E::Result*>);
static double Verify(unsigned cells,unsigned face,unsigned seed)
{
    H::Certificate c;
    REQUIRE(!c.Geometry()&&c.RadiusMetres()==0.);
    E::Request req;req.coarseCells=cells;req.refinedFace=static_cast<E::Face>(face);req.seed=seed;
    REQUIRE(H::Build(c,req)==E::Status::Ok);
    auto mesh=&c.Geometry()->mesh;
    auto r=c.RadiusMetres(); long double minPlane=1.e30L;
    REQUIRE(r>3000000.&&r<G::EarthSurfaceWindow.radius+G::EarthSurfaceWindow.maxDisplacement);
    REQUIRE(c.OuterRadiusMetres()>=r);
    for(const auto& v:mesh->vertices) for(bool fp:{false,true}){
        const auto p=Ref(v.position,fp);
        REQUIRE(std::sqrt(Dot(p,p))*G::MetresPerSceneUnit<=c.OuterRadiusMetres());
    }
    for(bool fp:{false,true})
        for(std::size_t i=0;i<mesh->indices.size();i+=3){
            const RefP a=Ref(mesh->vertices[mesh->indices[i]].position,fp);
            const RefP b=Ref(mesh->vertices[mesh->indices[i+1]].position,fp);
            const RefP d=Ref(mesh->vertices[mesh->indices[i+2]].position,fp);
            const RefP n=Cross(Sub(b,a),Sub(d,a));
            const auto plane=G::MetresPerSceneUnit*Dot(a,n)/std::sqrt(Dot(n,n));
            if(plane<r) std::fprintf(stderr,"cells=%u face=%u seed=%u fp=%d tri=%zu plane=%.12Lf r=%.12f gap=%.12Lf mm\n",cells,face,seed,fp,i/3,plane,r,(plane-r)*1000);
            REQUIRE(plane>=r);minPlane=(std::min)(plane,minPlane);
        }
    REQUIRE(minPlane-r<3.L); // Not an arbitrary fixed shrinkage.
    // Certificate can only originate from an internally built cohort. On failure
    // its immutable prior mesh remains paired with the *old* radius.
    auto old=c.Geometry();auto copy=c;
    req.limits.maxTriangles=0;
    REQUIRE(H::Build(c,req)==E::Status::LimitExceeded&&c.Geometry()==old&&r==c.RadiusMetres());
    req.limits={};req.coarseCells=0;
    REQUIRE(H::Build(c,req)==E::Status::InvalidInput&&c.Geometry()==old);
    req.coarseCells=cells;
    REQUIRE(H::Build(c,req,0)==E::Status::LimitExceeded&&c.Geometry()==old);
    auto moved=std::move(c);
    REQUIRE(!c.Geometry()&&c.RadiusMetres()==0.&&moved.Geometry()==copy.Geometry());
    // A coarse, inscribed mesh cannot use the analytic radial displacement envelope as its occluder.
    if(cells==1) REQUIRE(r<G::EarthSurfaceWindow.radius-G::EarthSurfaceWindow.maxDisplacement);
    return r;
}
static void RejectBrokenTopology()
{
    H::Certificate snap;E::Request req;req.coarseCells=2;
    REQUIRE(H::Build(snap,req)==E::Status::Ok);
    const auto original=snap.Geometry()->mesh;
    double out=73.,outer=97.;
    auto reject=[&](auto mutate){
        auto copy=original;mutate(copy);
        REQUIRE(!H::Detail::Measure(copy,out,outer)&&out==73.&&outer==97.);
    };
    reject([](auto& m){m.indices.resize(m.indices.size()-3);}); // open seam
    reject([](auto& m){std::swap(m.indices[0],m.indices[1]);}); // flipped face
    reject([](auto& m){auto ids=m.indices;m.indices.insert(m.indices.end(),ids.begin(),ids.end());}); // four uses/edge
    reject([](auto& m){m.indices[2]=m.indices[1];});
    reject([](auto& m){m.indices[0]=static_cast<std::uint32_t>(m.vertices.size());});
    reject([](auto& m){m.vertices[m.indices[0]].position.x=std::numeric_limits<double>::quiet_NaN();});
    reject([](auto& m){m.vertices[m.indices[0]].position.z=std::numeric_limits<double>::infinity();});
    reject([](auto& m){m.indices[0]=static_cast<std::uint32_t>(m.vertices.size());
                        m.vertices.push_back(m.vertices[m.indices[1]]);}); // position does not weld edge indices
    const P a{1000.,0.,1000.},b{1000.+.00001,0.,1000.},c{1000.,100.,1000.};
    REQUIRE(H::Detail::PlaneLower(a,b,c)>0.);
    REQUIRE(H::Detail::PlaneLower(H::Detail::Rounded(a),H::Detail::Rounded(b),H::Detail::Rounded(c))==0.);
}

int main()
{
    RejectBrokenTopology();
    {
        H::Certificate c;
        REQUIRE(std::fegetround()==FE_TONEAREST);
        REQUIRE(std::fesetround(FE_UPWARD)==0);
        const auto refused=H::Build(c);
        REQUIRE(std::fesetround(FE_TONEAREST)==0);
        REQUIRE(refused==E::Status::InvalidGeometry&&!c.Geometry());
    }
    for(unsigned face=0;face<6;++face){Verify(1,face,0);Verify(4,face,123);}
    const double r=Verify(32,3,23);
    std::printf("closed horizon passed: %u checks; N32 radius=%.3f m\n",checks,r);
}
