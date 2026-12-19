#include "../source/rendering/field/planetstonefield.h"
#include "../source/rendering/field/planetfieldsplat.h"
#include "../source/rendering/field/planetpreviewgeometry.h"
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace F=UnifiedField;
namespace R=F::PlanetStoneField;
namespace P=F::PlanetField;
namespace S=F::PlanetFieldSplat;
static unsigned checks;
#define CHECK(...) do{++checks;if(!(__VA_ARGS__)){std::fprintf(stderr,"failed line %d: %s\n",__LINE__,#__VA_ARGS__);std::exit(1);}}while(false)
static F::Vec3 add(F::Vec3 a,F::Vec3 b,double t) {return {a.x+t*b.x,a.y+t*b.y,a.z+t*b.z};}
static double len(F::Vec3 a) {return std::hypot(a.x,a.y,a.z);}
int main()
{
    const P::Planet planet{6371000,6000,23,1};
    const auto elevation=[](F::Vec3 q,std::uint32_t seed){return P::Elevation{1000*q.x+2000*q.z+.01*seed,9};};
    const auto ground=[&](F::Vec3 p){return planet.SampleAt(p,elevation);};
    R::Options opt;
    opt.anchorDirection={0,1,0}; opt.seed=17; opt.count=1; opt.spanMetres=3;
    opt.minRadiusMetres=.45; opt.maxRadiusMetres=.65; opt.material=77;
    R::Catalogue catalogue, again;
    CHECK(R::Build(planet,opt,elevation,catalogue)==R::Status::Ok);
    CHECK(catalogue.Count()==1 && !catalogue.At(1));
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::Ok);
    const auto stone=*catalogue.At(0);
    CHECK(again.At(0)->center.x==stone.center.x && again.At(0)->center.z==stone.center.z);
    CHECK(std::abs(len(stone.up)-1)<1.e-12 && std::abs(len(stone.tangent)-1)<1.e-12);
    const auto p=add(stone.center,stone.up,.40*stone.axes.y);
    auto occupied=R::SampleAt(catalogue,p,ground(p));
    CHECK(ground(p).value>0 && occupied.value<0 && occupied.material==77);
    CHECK(!occupied.ExteriorStepBound(occupied.value));
    const auto high=add(stone.center,stone.up,4.*opt.maxRadiusMetres);
    CHECK(R::SampleAt(catalogue,high,ground(high)).value==ground(high).value);
    CHECK(R::SampleAt(catalogue,high,ground(high)).material==9);
    const auto inside=add(stone.center,stone.up,-.5*stone.axes.y);
    CHECK(R::SampleAt(catalogue,inside,ground(inside)).value<=ground(inside).value);
    CHECK(!R::SampleAt(catalogue,high,F::Sample::Density(1.)).IsValid());
    CHECK(!R::SampleAt(catalogue,{0,std::numeric_limits<double>::quiet_NaN(),0},F::Sample::Implicit(-1.)).IsValid());
    for(int j=0;j<200;++j)
    {
        const auto pt=add(stone.center,stone.up,(-1.6+.018*j)*stone.axes.y);
        const auto base=ground(pt), actual=R::SampleAt(catalogue,pt,base);
        CHECK(actual.IsValid() && actual.value<=base.value);
        if(j==199)CHECK(actual.value>0);
    }
    const double width=4*opt.maxRadiusMetres;
    // Check the implicit union sign independently in stone-local coordinates.
    for(int x=-7;x<=7;++x) for(int y=-7;y<=7;++y) for(int z=-7;z<=7;++z)
    {
        const double a=(x+.21)/5,b=(y-.13)/5,c=(z+.37)/5;
        const auto q=add(add(add(stone.center,stone.tangent,a*stone.axes.x),stone.up,b*stone.axes.y),
                         stone.bitangent,c*stone.axes.z);
        const bool inRock=a*a+b*b+c*c<1 && .48*a+.86*b<.80 && -.63*a+.46*b+.61*c<.83;
        CHECK((R::SampleAt(catalogue,q,ground(q)).value<0)==(ground(q).value<0 || inRock));
    }
    const auto lower=F::Vec3{stone.center.x-width*.5,stone.center.y-width*.5,stone.center.z-width*.5};
    std::vector<S::Splat> splats;
    const auto field=[&](F::Vec3 q){return R::SampleAt(catalogue,q,ground(q));};
    CHECK(S::Build({lower,width/16.,16,4096},field,splats)==S::Status::Ok);
    unsigned rock=0,soil=0;
    double top=-100;
    for(const auto& s:splats)
    {
        CHECK(s.material==9 || s.material==77);
        if(s.material==77){++rock; top=(std::max)(top,ground(s.center).value);}
        else ++soil;
    }
    CHECK(rock>=4 && soil>=40 && top>.08);
    const auto visible=rock;
    opt.seed=18;
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::Ok);
    CHECK(again.At(0)->center.x!=stone.center.x);
    const auto oldCentre=again.At(0)->center;
    opt.count=16;
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::Ok && again.Count()==16);
    CHECK(again.At(0)->center.x==oldCentre.x && again.At(0)->center.z==oldCentre.z);
    opt.count=17;
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::BudgetExceeded && again.Count()==16);
    opt.count=1;opt.minRadiusMetres=2;
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::InvalidInput && again.Count()==16);
    opt.minRadiusMetres=.45;opt.anchorDirection={0,0,0};
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::InvalidInput && again.Count()==16);
    opt.anchorDirection={1,0,0};
    CHECK(R::Build(planet,opt,[](F::Vec3,std::uint32_t){return P::Elevation{9000,0};},again)==R::Status::InvalidInput);
    CHECK(again.Count()==16);
    opt.count=0;
    CHECK(R::Build(planet,opt,elevation,again)==R::Status::Ok && again.Count()==0);
    const auto g=ground(p);
    const auto empty=R::SampleAt(again,p,g);
    CHECK(empty.IsValid() && empty.value==g.value && empty.material==g.material && empty.quality==g.quality);
    const auto& earth=F::PlanetPreviewGeometry::EarthSurfaceWindow;
    const auto realElevation=[](F::Vec3 d,std::uint32_t seed){
        return P::Elevation{PlanetRelief::EarthLike(d,seed),33u};
    };
    opt.count=1;opt.anchorDirection={.33,.89,-.173};opt.seed=892;
    CHECK(R::Build(earth,opt,realElevation,again)==R::Status::Ok);
    const auto real=*again.At(0);
    const auto q=add(real.center,real.up,.4*real.axes.y);
    const auto original=earth.SampleAt(q,realElevation);
    CHECK(original.value>0 && R::SampleAt(again,q,original).value<0 && R::SampleAt(again,q,original).material==77);
    // Directions are not world positions: their finite magnitude must not matter.
    auto huge=opt;
    const double m=std::numeric_limits<double>::max();
    huge.anchorDirection={m,m,0};
    R::Catalogue scaled;
    CHECK(R::Build(earth,huge,realElevation,scaled)==R::Status::Ok);
    huge.anchorDirection={1,1,0};
    R::Catalogue normal;
    CHECK(R::Build(earth,huge,realElevation,normal)==R::Status::Ok);
    CHECK(std::abs(scaled.At(0)->center.x-normal.At(0)->center.x)<1.e-8);
    // Opting into centimetric detail at a coordinate scale that cannot represent it fails.
    const P::Planet giant{1.e18,100.,23,9};
    CHECK(R::Build(giant,opt,realElevation,again)==R::Status::InvalidInput && again.At(0)->center.x==real.center.x);
    std::printf("planet stone field: %u checks, %u rock splats, %u terrain splats; rock exposure %.4f m\n",checks,visible,soil,top);
}
