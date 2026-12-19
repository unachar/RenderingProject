#include "rendering/field/planetpatchpreview.h"
#include "rendering/field/planethydraulic.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <span>
#include <utility>

namespace H = UnifiedField::PlanetHydraulic;
namespace Q = UnifiedField::PlanetPatch;
namespace E = UnifiedField::PlanetPatchErosion;
namespace P = UnifiedField::PlanetPatchPreview;
using UnifiedField::Vec3;

unsigned checks = 0;
#define CHECK(...) do { ++checks; if (!(__VA_ARGS__)) { std::fprintf(stderr,"hydraulic test failed at %d: %s\n",__LINE__,#__VA_ARGS__); std::exit(1); } } while (false)

static void Transport()
{
    // One analytically predictable drop: Legacy loses what it carries at
    // cutoff; the regional policy returns it to the last valid position.
    const TerrainHydraulic::Parameters<float> params{0.f,1.f,1.f,0.f,4.f};
    std::array<float,9> legacy{3,2,1,3,2,1,3,2,1}, settled=legacy;
    const auto startAtOrigin=[] { return 0.f; };
    TerrainHydraulic::Run<false>(std::span<float>(legacy),3,3,1.f,1,1,params,startAtOrigin);
    TerrainHydraulic::Run<true>(std::span<float>(settled),3,3,1.f,1,1,params,startAtOrigin);
    CHECK(legacy==std::array<float,9>{2,2,1,3,2,1,3,2,1});
    CHECK(settled==std::array<float,9>{2,3,1,3,2,1,3,2,1});

    H::Result a,b;
    const PlanetErosion::Patch patch{-11,-7,43,27,32};
    const auto raw=[](auto x,auto z){ return 100.0 - 2.0*x + 3.0*std::sin(z*.7) + 3.0*std::cos(x*.3); };
    const auto flat=[](auto,auto){ return 14.0; };
    const H::Settings settings;
    CHECK(H::Bake(patch,settings,23,flat,a)==H::Status::Ok);
    CHECK(a.deltaMetres.size()==43*27 &&
          std::all_of(a.deltaMetres.begin(),a.deltaMetres.end(),[](double d){return d==0;}) &&
          a.summedHeightChangeMetres==0 && a.exportedHeightMetres==0);
    CHECK(H::Bake(patch,settings,23,raw,a)==H::Status::Ok);
    CHECK(H::Bake(patch,settings,23,raw,b)==H::Status::Ok && a.deltaMetres==b.deltaMetres && a.steps==b.steps);
    CHECK(H::Bake(patch,settings,24,raw,b)==H::Status::Ok && a.deltaMetres!=b.deltaMetres);
    CHECK(a.steps>0 && a.steps<=H::MaxWork && a.droplets<=H::MaxDroplets && a.exportedHeightMetres>0 &&
          std::abs(a.summedHeightChangeMetres+a.exportedHeightMetres)<1e-7);
    const auto [lo,hi]=std::minmax_element(a.deltaMetres.begin(),a.deltaMetres.end());
    CHECK(*lo < -.1 && *hi > .1);
    const auto old=a.deltaMetres;
    auto bad=settings;
    bad.lifetime=H::MaxLifetime+1;
    CHECK(H::Bake(patch,bad,23,raw,a)==H::Status::LimitExceeded && a.deltaMetres==old);
    bad=settings; bad.evaporation=std::numeric_limits<double>::quiet_NaN();
    CHECK(H::Bake(patch,bad,23,raw,a)==H::Status::InvalidInput && a.deltaMetres==old);
    bad=settings; bad.maxDeltaMetres=0.01;
    CHECK(H::Bake(patch,bad,23,raw,a)==H::Status::LimitExceeded && a.deltaMetres==old);
    auto outside=patch; outside.x=(std::numeric_limits<std::int64_t>::min)();
    CHECK(H::Bake(outside,settings,23,raw,a)==H::Status::InvalidInput && a.deltaMetres==old);
    outside=patch; outside.width=H::MaxPaddedAxis;
    CHECK(H::Bake(outside,settings,23,raw,a)==H::Status::LimitExceeded && a.deltaMetres==old);
    outside=patch; outside.width=outside.depth=180;
    CHECK(H::Bake(outside,settings,23,raw,a)==H::Status::LimitExceeded && a.deltaMetres==old);
    CHECK(H::Bake(patch,settings,23,[](auto,auto){return std::numeric_limits<double>::infinity();},a)
              ==H::Status::InvalidSample && a.deltaMetres==old);
    bad=settings; bad.density=0;
    CHECK(H::Bake(patch,bad,23,raw,a)==H::Status::Ok && a.steps==0 && a.droplets==0 &&
          std::all_of(a.deltaMetres.begin(),a.deltaMetres.end(),[](double d){return d==0;}));
}

static void SharedCacheAndMesh()
{
    constexpr auto chart=P::Detail::HydraulicChart;
    constexpr auto tile=P::Detail::HydraulicTile;
    constexpr auto settings=P::Detail::HydraulicSettings;
    E::Cache shared,disabled;
    CHECK(shared.BuildHydraulic(chart,tile,settings)==E::Status::Ok);
    auto noop=settings; noop.density=0;
    CHECK(disabled.BuildHydraulic(chart,tile,noop)==E::Status::Ok);
    double min=0,max=0;
    for (int i=-30;i<=30;++i)
        for (int j=-15;j<=15;++j)
        {
            const Vec3 dir{1.0,(i+.31)*chart.spacingMetres/chart.referenceRadiusMetres,
                           (j+.47)*chart.spacingMetres/chart.referenceRadiusMetres};
            UnifiedField::PlanetField::Elevation a,b;
            CHECK(shared.Lookup(dir,chart.seed,a)==E::Status::Ok && disabled.Lookup(dir,chart.seed,b)==E::Status::Ok);
            CHECK(b.height==PlanetRelief::EarthLike(dir,chart.seed));
            min=std::min(min,a.height-b.height); max=std::max(max,a.height-b.height);
        }
    CHECK(min < -1 && max > 1);
    UnifiedField::PlanetField::Elevation untouched{87,45};
    CHECK(shared.Lookup({1.0,0.1,0},chart.seed,untouched)==E::Status::OutOfCoverage && untouched.height==87);
    CHECK(shared.Lookup({1.0,0,0},chart.seed^1u,untouched)==E::Status::SeedMismatch && untouched.material==45);
    const auto old=shared({1.0,0,0},chart.seed).height;
    auto over=settings; over.lifetime=H::MaxLifetime+1;
    CHECK(shared.BuildHydraulic(chart,tile,over)==E::Status::LimitExceeded && shared({1.0,0,0},chart.seed).height==old);

    constexpr UnifiedField::PlanetField::Planet planet{chart.referenceRadiusMetres, E::MaxDisplacementMetres, chart.seed, 0};
    Q::Result a,b;
    // Build east first. Both extractions see exactly the same regional field,
    // including normal probes across the internal boundary.
    CHECK(Q::Build(planet,Q::Request{{388,0,0},32,0,512,{14,0,-16}},shared,b)==Q::Status::Ok);
    CHECK(Q::Build(planet,Q::Request{{388,-1,0},32,0,512,{14,0,-16}},shared,a)==Q::Status::Ok);
    const auto seam=[](const Q::Result& tileMesh)
    {
        std::map<std::pair<double,double>,Vec3> out;
        for (const auto& v:tileMesh.mesh.vertices)
        {
            CHECK(std::isfinite(v.normal.x) && v.normal.x>.65);
            if (tileMesh.origin.y+v.position.y==0)
                out.emplace(std::pair{tileMesh.origin.x+v.position.x,tileMesh.origin.z+v.position.z},
                            Vec3{v.normal.x,v.normal.y,v.normal.z});
        }
        return out;
    };
    const auto left=seam(a), right=seam(b);
    CHECK(left.size()>20 && left.size()==right.size());
    for (const auto& [key,normal]:left)
    {
        CHECK(right.contains(key));
        const auto bnormal=right.at(key);
        CHECK(normal.x*bnormal.x+normal.y*bnormal.y+normal.z*bnormal.z>1-1e-10);
    }
    FieldSurface::Mesh baked;
    CHECK(P::BuildHydraulic(baked)==FieldSurface::Status::Ok && !baked.vertices.empty() &&
          baked.indices.size()==a.mesh.indices.size()+b.mesh.indices.size());
    std::printf("Shared hydraulic chart: %.3f .. %.3f m vs raw; %zu exact seam positions with matching normals; %zu triangles\n",
                min,max,left.size(),baked.indices.size()/3);
}

int main()
{
    Transport();
    SharedCacheAndMesh();
    std::printf("planet_hydraulic: %u checks passed\n",checks);
}
