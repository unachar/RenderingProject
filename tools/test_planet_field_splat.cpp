#include "rendering/field/planetfieldsplat.h"
#include "rendering/field/planetfield.h"

#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F = UnifiedField;
namespace S = F::PlanetFieldSplat;

static unsigned checks;
#define CHECK(test) do { ++checks; if (!(test)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#test); std::exit(1); } } while(false)

int main()
{
    constexpr double r = 6371000.;
    std::vector<S::Splat> splats;
    const S::Options near{{r-0.04,-0.04,-0.04},0.01,8,4096};
    auto plane=[](F::Vec3 p){ return F::Sample::Implicit(1.e6*((p.x-r) + .002*(p.y-.3*p.z)),17); };
    CHECK(S::Build(near,plane,splats)==S::Status::Ok);
    CHECK(splats.size()>=64 && splats.size()<=80);
    for (auto s:splats)
    {
        CHECK(std::abs(plane(s.center).value)<.003);
        CHECK(s.normal.x>.9999 && std::abs(s.normal.y-.002)<2.e-7 && std::abs(s.normal.z+.0006)<2.e-7);
        CHECK(s.radius>0 && s.radius<=near.cellSize && s.material==17);
    }
    const auto first=splats;
    CHECK(S::Build(near,plane,splats)==S::Status::Ok);
    CHECK(first.size()==splats.size());
    for (std::size_t i=0;i<first.size();++i)
        CHECK(first[i].center.x==splats[i].center.x && first[i].center.y==splats[i].center.y &&
              first[i].center.z==splats[i].center.z && first[i].normal.y==splats[i].normal.y);
    auto budget=near;
    budget.maxSplats=1;
    CHECK(S::Build(budget,plane,splats)==S::Status::BudgetExceeded);
    CHECK(splats.size()==first.size() && splats[0].center.x==first[0].center.x);
    CHECK(S::Build(near,[](F::Vec3){return F::Sample{};},splats)==S::Status::InvalidInput);
    CHECK(splats.size()==first.size());
    CHECK(S::Build(near,[](F::Vec3){return F::Sample::Density(1.);},splats)==S::Status::InvalidInput);
    CHECK(splats.size()==first.size());
    auto invalid=near;
    invalid.origin.x=1.e100;
    CHECK(S::Build(invalid,plane,splats)==S::Status::InvalidInput);
    invalid=near;
    invalid.cells=17;
    CHECK(S::Build(invalid,plane,splats)==S::Status::InvalidInput);
    // A half-ULP nominal gradient step may round back to the same coordinate.
    const double coarseOrigin=std::ldexp(1.,46);
    const auto coarse=[=](F::Vec3 p){return F::Sample::Implicit((p.x-coarseOrigin)-.5,9);};
    CHECK(S::Build({{coarseOrigin,0,0},1,1,1},coarse,splats)==S::Status::Ok);
    CHECK(splats.size()==1 && splats[0].normal.x==1. && splats[0].center.x==coarseOrigin+.5);
    auto zeroPlane=[](F::Vec3 p){return F::Sample::Implicit(p.x,99);};
    CHECK(S::Build({{-1,0,0},.25,4,16},zeroPlane,splats)==S::Status::Ok && splats.size()==16);
    CHECK(S::Build({{0,0,0},.25,4,16},zeroPlane,splats)==S::Status::Ok && splats.empty());
    auto empty=[](F::Vec3){return F::Sample::Implicit(1.,0);};
    CHECK(S::Build(near,empty,splats)==S::Status::Ok && splats.empty());
    CHECK(S::Build({{-1,0,0},.25,4,0},zeroPlane,splats)==S::Status::BudgetExceeded);
    CHECK(splats.empty());
    const auto enclosed=[](F::Vec3 p){
        return F::Sample::Implicit(std::hypot(p.x-.5,p.y-.5,p.z-.5)-.1,3);
    };
    CHECK(S::Build({{0,0,0},1,1,1},enclosed,splats)==S::Status::Ok && splats.empty());
    const auto varyingScale=[](F::Vec3 p){
        return F::Sample::Implicit((p.x*p.x-.25)*std::exp(20*std::tanh(1000*(p.y-.5))),3);
    };
    CHECK(S::Build({{0,0,0},1,1,1},varyingScale,splats)==S::Status::Ok && splats.size()==1);
    CHECK(std::abs(splats[0].center.x-.5)<1.e-6 && splats[0].normal.x>.99999);
    // Non-distance planetary residual with angular elevation; no training assets.
    F::PlanetField::Planet planet{r,8000.,555u,1u};
    auto elevation=[](F::Vec3 q,std::uint32_t seed){return F::PlanetField::Elevation{5000.*q.y + .001*seed,7};};
    auto spherical=[&](F::Vec3 p){return planet.SampleAt(p,elevation);};
    const S::Options terrain{{r-1200,-1000,-1000},250,8,1000};
    CHECK(S::Build(terrain,spherical,splats)==S::Status::Ok && splats.size()>=64);
    for (auto s:splats)
    {
        CHECK(std::abs(spherical(s.center).value)<.001 && s.material==7);
        CHECK(s.normal.x>.9999 && s.normal.y<-.0006 && s.normal.y>-.001);
    }
    std::printf("planet field splat: %u checks, terrestrial brick %zu splats\n",checks,splats.size());
}
