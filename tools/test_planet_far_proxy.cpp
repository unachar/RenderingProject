// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Itools/field_mesh_bridge_cpu_test/stubs -Isource tools/test_planet_far_proxy.cpp -o /tmp/test_planet_far_proxy
#include "rendering/field/fieldmeshbridge.h"
#include "rendering/field/planetfarproxy.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <vector>

namespace P=UnifiedField::PlanetFarProxy;
namespace G=UnifiedField::PlanetPreviewGeometry;
namespace F=FieldSurface::detail;
using V=FieldSurface::Vec3;
using Point=std::array<double,3>;
using Edge=std::array<Point,2>;
using Windings=std::array<unsigned,2>;
static unsigned checks=0;
static void Check(bool ok,int line)
{
    ++checks;
    if(!ok){std::fprintf(stderr,"planet_far_proxy failed at line %d\n",line);std::exit(EXIT_FAILURE);}
}
#define CHECK(x) Check((x),__LINE__)
static Point Key(V p) {return {p.x,p.y,p.z};}
static V Scale(V p,double x){return {p.x*x,p.y*x,p.z*x};}
static V Add(V a,V b){return {a.x+b.x,a.y+b.y,a.z+b.z};}
static double Norm(V p){return std::hypot(p.x,p.y,p.z);}
static V Pos(const Vertex& v){return {v.Pos.x,v.Pos.y,v.Pos.z};}
static V Normal(const Vertex& v){return {v.Normal.x,v.Normal.y,v.Normal.z};}

static double ProveClosed(const P::Result& r,const std::vector<Vertex>& draw)
{
    std::map<Edge,Windings> edges;
    std::map<Point,Point> normals;
    std::vector<V> floatPositions;
    floatPositions.reserve(r.mesh.vertices.size());
    for(const auto& v:r.mesh.vertices)
        floatPositions.push_back({static_cast<float>(v.position.x),static_cast<float>(v.position.y),
                                  static_cast<float>(v.position.z)});
    double planeMin=std::numeric_limits<double>::infinity();
    double convexViolation=0.0;
    for(std::size_t i=0;i<draw.size();i+=3u)
    {
        const auto a=Pos(draw[i]),b=Pos(draw[i+1u]),c=Pos(draw[i+2u]);
        const auto n=F::unit(F::cross(F::sub(b,a),F::sub(c,a)));
        CHECK(F::dot(n,a)>0.0&&F::dot(n,b)>0.0&&F::dot(n,c)>0.0);
        const auto plane=F::dot(n,a)*G::MetresPerSceneUnit;
        CHECK(plane>=r.innerRadiusMetres-r.chordEnvelopeMetres);
        planeMin=(std::min)(planeMin,plane);
        for(const auto p:floatPositions)
            convexViolation=(std::max)(convexViolation,F::dot(n,F::sub(p,a))*G::MetresPerSceneUnit);
        for(unsigned j=0;j<3u;++j)
        {
            const auto p=Pos(draw[i+j]),q=Pos(draw[i+(j+1u)%3u]);
            const std::array<double,3> boundsMin{r.bounds.min.x,r.bounds.min.y,r.bounds.min.z};
            const std::array<double,3> boundsMax{r.bounds.max.x,r.bounds.max.y,r.bounds.max.z};
            CHECK(Norm(p)*G::MetresPerSceneUnit<r.innerRadiusMetres);
            const auto k=Key(p),l=Key(q);
            CHECK(k!=l);
            for(unsigned axis=0;axis<3u;++axis) CHECK(k[axis]>=boundsMin[axis]&&k[axis]<=boundsMax[axis]);
            const auto inserted=normals.emplace(k,Key(Normal(draw[i+j])));
            CHECK(inserted.second||inserted.first->second==Key(Normal(draw[i+j])));
            if(k<l) ++edges[{k,l}][0];
            else ++edges[{l,k}][1];
        }
    }
    CHECK(normals.size()==r.mesh.vertices.size());
    for(const auto& [e,w]:edges){(void)e; CHECK((w==Windings{1,1}));}
    CHECK(normals.size()+draw.size()/3u==edges.size()+2u);
    CHECK(convexViolation<0.02);
    return planeMin;
}

static double RawPlaneMin(const FieldSurface::Mesh& mesh)
{
    double nearest=std::numeric_limits<double>::infinity();
    for(std::size_t i=0;i<mesh.indices.size();i+=3u)
    {
        const auto p=[&](unsigned j){return mesh.vertices.at(mesh.indices.at(i+j)).position;};
        const auto a=p(0),b=p(1),c=p(2);
        const auto n=F::unit(F::cross(F::sub(b,a),F::sub(c,a)));
        CHECK(F::dot(n,a)>0.0);
        nearest=(std::min)(nearest,F::dot(n,a)*G::MetresPerSceneUnit);
    }
    return nearest;
}

static double FirstHit(V eye,V ray,const std::vector<Vertex>& draw)
{
    double hit=std::numeric_limits<double>::infinity();
    for(std::size_t i=0;i<draw.size();i+=3u)
    {
        const auto a=Pos(draw[i]),b=Pos(draw[i+1u]),c=Pos(draw[i+2u]);
        const auto u=F::sub(b,a),v=F::sub(c,a);
        const auto p=F::cross(ray,v);
        const auto det=F::dot(u,p);
        if(!(det>1e-12)) continue; // Use the outside-facing triangle, as a culled proxy would.
        const auto t=F::sub(eye,a),q=F::cross(t,u);
        const auto alpha=F::dot(t,p)/det,beta=F::dot(ray,q)/det;
        if(alpha < -2e-11 || beta < -2e-11 || alpha+beta > 1.0+2e-11) continue;
        const auto d=F::dot(v,q)/det;
        if(d>=0.0) hit=(std::min)(hit,d);
    }
    return hit;
}

static void ReplayRays(const P::Result& r,const std::vector<Vertex>& draw)
{
    constexpr V dirs[]={{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1},{1,2,3},{-4,5,-2}};
    constexpr auto Unit=G::MetresPerSceneUnit;
    for(auto d:dirs)
    {
        d=F::unit(d);
        for(double altitude:{0.1,10.0,100.0,10000.0,400000.0,1500000.0})
        {
            const auto eye=Scale(d,(G::EarthSurfaceWindow.radius+altitude)/Unit);
            UnifiedField::PlanetFrame::Position encodedEye,encodedCentre;
            CHECK(G::EncodeScenePosition({r.sceneCentre.x+eye.x,r.sceneCentre.y+eye.y,r.sceneCentre.z+eye.z},encodedEye));
            CHECK(G::EncodeScenePosition(r.sceneCentre,encodedCentre));
            UnifiedField::Vec3 relative;
            CHECK(UnifiedField::PlanetFrame::Difference(G::SceneLattice,encodedEye,encodedCentre,relative)==
                UnifiedField::PlanetFrame::Status::Ok);
            const V camera{relative.x/Unit,relative.y/Unit,relative.z/Unit};
            const double t=FirstHit(camera,Scale(d,-1.0),draw);
            CHECK(std::isfinite(t));
            const double expected=(Norm(camera)*Unit-r.innerRadiusMetres);
            CHECK(t*Unit>=expected-0.01 && t*Unit<=expected+r.chordEnvelopeMetres+0.01);
            CHECK(!std::isfinite(FirstHit(camera,d,draw)));
            const auto tangent=F::unit(F::cross(d,std::abs(d.y)<0.8?V{0,1,0}:V{0,0,1}));
            const auto oblique=F::unit(Add(Scale(d,-1),Scale(tangent,0.25)));
            const auto obliqueHit=FirstHit(camera,oblique,draw);
            CHECK(std::isfinite(obliqueHit));
            const auto hit=Add(camera,Scale(oblique,obliqueHit));
            CHECK(Norm(hit)*Unit >= r.innerRadiusMetres-r.chordEnvelopeMetres-0.01);
            CHECK(Norm(hit)*Unit < r.innerRadiusMetres);
        }
    }
}

int main()
{
    P::Result r;
    double previousEnvelope=std::numeric_limits<double>::infinity();
    for(unsigned level=0;level<=P::MaxSubdivisions;++level)
    {
        CHECK(P::Build(r,level)==P::Status::Ok);
        const auto triangles=20u<<(2u*level);
        CHECK(r.mesh.indices.size()==3u*triangles&&r.mesh.vertices.size()==triangles/2u+2u);
        CHECK(r.innerRadiusMetres==G::EarthSurfaceWindow.radius-G::EarthSurfaceWindow.maxDisplacement);
        CHECK(r.sceneCentre.x==G::CentreScene().x&&r.sceneCentre.y==G::CentreScene().y&&r.sceneCentre.z==G::CentreScene().z);
        CHECK(r.reliefEnvelopeMetres>=r.chordEnvelopeMetres+2.0*G::EarthSurfaceWindow.maxDisplacement);
        CHECK(r.mesh.indices.size()*sizeof(Vertex)<=P::MaxTriangleListBytes);
        std::vector<Vertex> draw;
        CHECK(FieldMeshBridge::Expand(r.mesh,draw)&&draw.size()==r.mesh.indices.size());
        const double measured=(std::min)(ProveClosed(r,draw),RawPlaneMin(r.mesh));
        // The certified support is the inward-most of either representation;
        // float rounding can move a face away from the origin (or toward it).
        CHECK(r.innerRadiusMetres-measured<=r.chordEnvelopeMetres);
        CHECK(r.chordEnvelopeMetres-(r.innerRadiusMetres-measured)<0.05);
        CHECK(r.chordEnvelopeMetres<previousEnvelope);
        previousEnvelope=r.chordEnvelopeMetres;
        if(level==P::MaxSubdivisions)
        {
            CHECK(r.chordEnvelopeMetres>1000.0&&r.chordEnvelopeMetres<15000.0);
            ReplayRays(r,draw);
            std::printf("Far proxy: %zu vertices, %u triangles, %zu triangle-list bytes, "
                        "%.3f m chord envelope, %.3f m with relief\n",r.mesh.vertices.size(),triangles,
                        draw.size()*sizeof(Vertex),r.chordEnvelopeMetres,r.reliefEnvelopeMetres);
        }
    }
    const auto old=r.mesh.indices;
    const auto original=r.chordEnvelopeMetres;
    CHECK(P::Build(r,P::MaxSubdivisions+1u)==P::Status::InvalidInput);
    CHECK(r.mesh.indices==old && r.chordEnvelopeMetres==original);
    auto tight=P::Limits{};
    tight.maxTriangles=P::MaxTriangles-1u;
    CHECK(P::Build(r,P::MaxSubdivisions,tight)==P::Status::LimitExceeded);
    CHECK(r.mesh.indices==old && r.chordEnvelopeMetres==original);
    tight=P::Limits{};
    tight.maxVertices=2u;
    CHECK(P::Build(r,0u,tight)==P::Status::LimitExceeded);
    CHECK(r.mesh.indices==old && r.chordEnvelopeMetres==original);
    std::printf("planet_far_proxy: PASS (%u checks)\n",checks);
}
