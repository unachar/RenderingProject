#include "../source/rendering/field/planetrelativemesh.h"
#include "../source/rendering/field/planetfarproxy.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace
{
namespace P = UnifiedField::PlanetRelativeMesh;
namespace F = UnifiedField::PlanetFrame;
using UnifiedField::Vec3;
using P::Status;
using P::History;
unsigned checks = 0;
void Check(bool value, int line)
{
    ++checks;
    if (!value)
    {
        std::fprintf(stderr, "relative mesh check failed at %d\n", line);
        std::exit(1);
    }
}
#define CHECK(expr) Check((expr), __LINE__)
bool Same(F::RenderVec3 a, F::RenderVec3 b)
{
    using Bits = std::array<std::uint32_t, 3>;
    return std::bit_cast<Bits>(a) == std::bit_cast<Bits>(b);
}

void CloseAndDistantViews()
{
    constexpr std::int64_t k = (std::int64_t{1} << 51);
    constexpr std::int64_t r = 6371000;
    const F::Position centre{{k, -k, k}, {.25, -.125, .0625}};
    const F::Position oldCamera{{k+r, -k, k}, {.375, -.125, .0625}};
    const F::Position newCamera{{k+r+1, -k, k}, {.125, .125, -.0625}};
    F::Frame frame;
    CHECK(frame.Init({1}, centre.key, oldCamera) == F::Status::Ok);
    CHECK(frame.Advance(newCamera) == F::Status::Ok);
    std::vector<Vec3> points;
    for (int i=-50; i<=50; ++i)
        for (int j=-16; j<=16; ++j)
            points.push_back({static_cast<double>(r)+i/128., j/32., (i-j)/64.});
    points.push_back(points[12]);
    std::vector<P::Vertex> packed;
    CHECK(P::Pack(frame, centre, points, .001, History::Matched, packed) == Status::Ok);
    CHECK(packed.size()==points.size());
    for (std::size_t i=0;i<points.size();++i)
    {
        const auto p=points[i];
        CHECK(Same(packed[i].current, {float(p.x-r-.875),float(p.y-.25),float(p.z+.125)}));
        CHECK(Same(packed[i].previous, {float(p.x-r-.125),float(p.y),float(p.z)}));
    }
    CHECK(Same(packed[12].current,packed.back().current));
    CHECK(Same(packed[12].previous,packed.back().previous));
    std::vector<FieldSurface::Vertex> source;
    constexpr double scale=UnifiedField::PlanetPreviewGeometry::MetresPerSceneUnit;
    for (auto p:points) source.push_back({{p.x/scale,p.y/scale,p.z/scale},{0,1,0}});
    std::vector<P::Vertex> fromMesh;
    CHECK(P::PackPreviewVertices(frame,centre,source,.001,History::Matched,fromMesh)==Status::Ok);
    for (std::size_t i=0;i<packed.size();++i)
        CHECK(Same(packed[i].current,fromMesh[i].current)&&Same(packed[i].previous,fromMesh[i].previous));
    auto prior=packed;
    CHECK(frame.Rebase({-k,k,-k})==F::Status::Ok);
    CHECK(P::Pack(frame,centre,points,.001,History::Matched,packed)==Status::Ok);
    for (std::size_t i=0;i<packed.size();++i)
        CHECK(Same(prior[i].current,packed[i].current)&&Same(prior[i].previous,packed[i].previous));

    const F::Position orbit{{k+r+500000,-k,k},{}};
    CHECK(frame.Advance(orbit)==F::Status::Ok);
    // A centimetre cannot be promised around 500 km in binary32. A failed
    // request leaves the *entire* published previous batch intact.
    auto* storage=packed.data();
    CHECK(P::Pack(frame,centre,points,.01,History::Matched,packed)==Status::PrecisionLoss);
    CHECK(storage==packed.data()&&packed.size()==prior.size());
    for (std::size_t i=0;i<packed.size();++i)
        CHECK(Same(prior[i].current,packed[i].current)&&Same(prior[i].previous,packed[i].previous));
    CHECK(P::Pack(frame,centre,points,.2,History::Matched,packed)==Status::Ok);
    CHECK(frame.Advance(newCamera)==F::Status::Ok);
    CHECK(P::Pack(frame,centre,points,.01,History::Matched,packed)==Status::PrecisionLoss);
    CHECK(P::Pack(frame,centre,points,.01,History::Reset,packed)==Status::Ok);
    for (const auto& v:packed)
        CHECK(Same(v.current,v.previous));
}

void PublishedProxy()
{
    // Same indexed geometry and units as the closed Earth product. Actual
    // far-proxy geometry exercises a nontrivial mesh (not a chunk-local cap).
    namespace G=UnifiedField::PlanetPreviewGeometry;
    namespace Proxy=UnifiedField::PlanetFarProxy;
    Proxy::Result globe;
    CHECK(Proxy::Build(globe)==Proxy::Status::Ok);
    F::Position centre,view;
    CHECK(G::EncodeScenePosition(globe.sceneCentre,centre));
    const double radius=G::EarthSurfaceWindow.radius;
    CHECK(G::EncodeScenePosition({globe.sceneCentre.x,globe.sceneCentre.y+(radius+1500000.)/
                                  G::MetresPerSceneUnit,globe.sceneCentre.z},view));
    F::Frame frame;
    CHECK(frame.Init(G::SceneLattice,{},view)==F::Status::Ok);
    std::vector<P::Vertex> out;
    CHECK(P::PackPreviewVertices(frame,centre,globe.mesh.vertices,4.0,History::Matched,out)==Status::Ok);
    CHECK(out.size()==globe.mesh.vertices.size());
    for (std::size_t i=0;i<out.size();++i)
    {
        const auto p=globe.mesh.vertices[i].position;
        const long double cx=static_cast<long double>(p.x)*G::MetresPerSceneUnit;
        const long double cy=static_cast<long double>(p.y)*G::MetresPerSceneUnit-(radius+1500000.);
        const long double cz=static_cast<long double>(p.z)*G::MetresPerSceneUnit;
        CHECK(std::abs(out[i].current.x-cx)<=.5L&&std::abs(out[i].current.y-cy)<=.5L&&
              std::abs(out[i].current.z-cz)<=.5L);
        CHECK(Same(out[i].current,out[i].previous));
    }
}

void SharedGlobeWithNearDetail()
{
    namespace G=UnifiedField::PlanetPreviewGeometry;
    constexpr std::int64_t k=std::int64_t{1}<<45;
    constexpr double r=G::EarthSurfaceWindow.radius, scale=G::MetresPerSceneUnit;
    const F::Position centre{{k,-k,k},{}};
    const F::Position oldCamera{{k+static_cast<std::int64_t>(r)+3,-k,k},{}};
    const F::Position camera{{k+static_cast<std::int64_t>(r)+3,-k,k},{.004,0,0}};
    F::Frame frame;
    CHECK(frame.Init({1},centre.key,oldCamera)==F::Status::Ok);
    CHECK(frame.Advance(camera)==F::Status::Ok);
    const std::array<FieldSurface::Vertex,4> points{{
        {{r/scale,0,0},{}}, {{(r+.007)/scale,.001/scale,0},{}},
        {{-r/scale,0,0},{}}, {{r/scale,0,0},{}}
    }};
    const std::array<double,4> steps{.01,.01,4.,.5};
    std::vector<P::Vertex> out;
    CHECK(P::PackPreviewVertices(frame,centre,points,.01,History::Matched,out)==Status::PrecisionLoss);
    CHECK(out.empty());
    CHECK(P::PackPreviewVertices(frame,centre,points,steps,History::Matched,out)==Status::Ok);
    CHECK(out.size()==points.size());
    CHECK(std::abs(out[0].current.x+3.004)<1e-6);
    CHECK(std::abs(out[1].current.x+2.997)<1e-6);
    CHECK(std::abs(out[1].previous.x+2.993)<1e-6);
    CHECK(std::abs(out[2].current.x+2*r+3.004)<1);
    CHECK(Same(out[0].current,out[3].current)&&Same(out[0].previous,out[3].previous));

    const auto* prev=out.data();
    const auto saved=out;
    auto unchanged=[&](){
        CHECK(out.data()==prev&&out.size()==saved.size());
        for (std::size_t i=0;i<out.size();++i)
            CHECK(Same(out[i].current,saved[i].current)&&Same(out[i].previous,saved[i].previous));
    };
    auto invalid=steps;
    invalid[3]=std::numeric_limits<double>::quiet_NaN();
    CHECK(P::PackPreviewVertices(frame,centre,points,invalid,History::Matched,out)==Status::InvalidInput);
    unchanged();
    invalid=steps; invalid[2]=.1;
    CHECK(P::PackPreviewVertices(frame,centre,points,invalid,History::Matched,out)==Status::PrecisionLoss);
    unchanged();
    CHECK(P::PackPreviewVertices(frame,centre,points,std::span<const double>(steps).first(3),
                                 History::Matched,out)==Status::InvalidInput);
    unchanged();
    CHECK(P::PackPreviewVertices(frame,centre,points,steps,History::Matched,out,4*sizeof(P::Vertex)-1)
          ==Status::LimitExceeded);
    unchanged();
}

void AtomicAndBudgets()
{
    F::Frame frame;
    F::Position centre{};
    CHECK(frame.Init({1}, {}, centre)==F::Status::Ok);
    const std::array<Vec3,3> points{{{1.25,2.5,-3.75},{-0.,+0.,-0.},{+0.,-0.,+0.}}};
    std::vector<P::Vertex> packed;
    const std::size_t bytes=points.size()*sizeof(P::Vertex);
    CHECK(P::Pack(frame,centre,points,.125,History::Matched,packed,bytes)==Status::Ok);
    CHECK(sizeof(P::Vertex)==24);
    CHECK(Same(packed[1].current,{})&&Same(packed[2].previous,{}));
    const auto* storage=packed.data();
    const auto saved=packed;
    auto unchanged=[&](){
        CHECK(storage==packed.data()&&packed.size()==saved.size());
        for (std::size_t i=0;i<saved.size();++i)
            CHECK(Same(saved[i].current,packed[i].current)&&Same(saved[i].previous,packed[i].previous));
    };
    CHECK(P::Pack(frame,centre,points,.125,History::Matched,packed,bytes-1)==Status::LimitExceeded);
    unchanged();
    auto invalid=points;
    invalid.back().x=std::numeric_limits<double>::quiet_NaN();
    CHECK(P::Pack(frame,centre,invalid,.125,History::Matched,packed)==Status::InvalidInput);
    unchanged();
    invalid.back()={1.e18,1.,2.};
    CHECK(P::Pack(frame,centre,invalid,.125,History::Matched,packed)==Status::PrecisionLoss);
    unchanged();
    CHECK(P::Pack(frame,centre,points,0,History::Matched,packed)==Status::InvalidInput);
    CHECK(P::Pack(frame,centre,points,std::numeric_limits<double>::infinity(),History::Matched,packed)==Status::InvalidInput);
    CHECK(P::Pack(frame,centre,points,.125,static_cast<History>(77),packed)==Status::InvalidInput);
    CHECK(P::Pack(F::Frame{},centre,points,.125,History::Matched,packed)==Status::InvalidInput);
    CHECK(P::Pack(frame,centre,{},.125,History::Matched,packed)==Status::InvalidInput);
    CHECK(P::Pack(frame,{{},{.5,0,0}},points,.125,History::Matched,packed)==Status::InvalidInput);
    unchanged();
    const std::vector<Vec3> over(P::MaxVertices+1);
    CHECK(P::Pack(frame,centre,over,.125,History::Matched,packed,std::numeric_limits<std::size_t>::max())==Status::LimitExceeded);
    unchanged();
    CHECK(P::Pack(frame,centre,std::span<const Vec3>(over).first(P::MaxVertices),.125,
                  History::Matched,packed)==Status::Ok);
    CHECK(packed.size()==P::MaxVertices);
}
}
int main()
{
    CloseAndDistantViews();
    AtomicAndBudgets();
    PublishedProxy();
    SharedGlobeWithNearDetail();
    std::printf("planet_relative_mesh: %u checks passed\n",checks);
}
