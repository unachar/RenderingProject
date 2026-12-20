#include "rendering/field/planetsplatwindow.h"
#include <cstdio>
#include <cstdlib>

namespace F=UnifiedField;
namespace W=F::PlanetSplatWindow;
static unsigned passes=0;
#define CHECK(cond) do { ++passes; if (!(cond)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#cond); std::exit(1); } } while(false)

int main()
{
    W::Window a{},b{},c{};
    W::Change change{};
    constexpr double r=6371000.;
    // At the terrestrial coordinate the lattice remains aligned to exact quarters.
    CHECK(W::Build({r+.001,-.001,0.1},-2,a));
    CHECK(a.center.x==1592750 && a.center.y==-1 && a.center.z==0);
    CHECK(a.keys.size()==27);
    CHECK(W::Build({r+3.99,-.002,3.99},-2,b));
    CHECK(W::Delta(a,b,change) && change.retainCount==27 && change.addCount==0 && change.removeCount==0);
    CHECK(W::Build({r+4.,-.002,3.99},-2,c));
    CHECK(W::Delta(a,c,change) && change.retainCount==18 && change.addCount==9 && change.removeCount==9);
    for (unsigned i=0;i<change.retainCount;++i)
    {
        const auto slot=change.retain[i];
        CHECK(a.keys[slot.oldIndex]==c.keys[slot.newIndex]);
    }
    CHECK(W::Build({r+4.,0.,4.},-2,c));
    CHECK(W::Delta(a,c,change) && change.retainCount==8 && change.addCount==19 && change.removeCount==19);
    CHECK(W::Build({r,0,0},-3,c));
    CHECK(W::Delta(a,c,change) && change.retainCount==0 && change.addCount==27 && change.removeCount==27);
    CHECK(W::Build({std::nextafter(0.,-1.),-.001,-4.},-2,c));
    CHECK(c.center.x==-1 && c.center.y==-1 && c.center.z==-1);
    CHECK(!W::Build({std::ldexp(1.,60),0,0},-2,c));
    CHECK(c.center.x==-1);
    CHECK(!W::Build({r,0,0},-21,c) && c.center.x==-1);
    CHECK(!W::Build({0,std::numeric_limits<double>::infinity(),0},-2,c));
    auto broken=a;
    broken.keys[0]=a.keys[1];
    CHECK(!W::Delta(broken,c,change) && change.addCount==27);
    F::PlanetFieldSplat::Options brick;
    CHECK(W::Brick(a.keys.front(),brick));
    auto next=a.keys.front(); ++next.x;
    F::PlanetFieldSplat::Options adj;
    CHECK(W::Brick(next,adj));
    CHECK(std::fma(16.,brick.cellSize,brick.origin.x)==adj.origin.x);
    const auto plane=[r](F::Vec3 p){return F::Sample::Implicit((p.x-r)+.08*p.y,2);};
    constexpr std::uint16_t budget=256;
    brick.maxSplats=budget;
    adj.maxSplats=budget;
    std::vector<F::PlanetFieldSplat::Splat> surfels;
    unsigned nonEmpty=0;
    for (const auto key:a.keys)
    {
        CHECK(W::Brick(key,brick));
        CHECK(F::PlanetFieldSplat::Build(brick,plane,surfels)==F::PlanetFieldSplat::Status::Ok);
        if (!surfels.empty()) ++nonEmpty;
    }
    CHECK(nonEmpty>0 && nonEmpty<27);
    std::printf("planet splat window: %u checks; %u/27 real splat bricks occupied\n",passes,nonEmpty);
}
