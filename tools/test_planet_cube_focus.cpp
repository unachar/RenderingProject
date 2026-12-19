// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource tools/test_planet_cube_focus.cpp -o /tmp/test_cube_focus && /tmp/test_cube_focus
#include "rendering/field/planetcubefocus.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <optional>

namespace P = UnifiedField::PlanetCubeFocus;
using V = UnifiedField::Vec3;
using F = P::Face;
static unsigned checks;
static void Check(bool yes,int line)
{
    ++checks;
    if (!yes) { std::fprintf(stderr,"planet_cube_focus: failed line %d\n",line);std::exit(1); }
}
#define CHECK(x) Check((x),__LINE__)

static void Expect(V v,std::optional<F> prev,F want)
{
    F result = F::NegativeZ;
    CHECK(P::Select(v,prev,result));
    CHECK(result == want);
}

int main()
{
    constexpr F px=F::PositiveX,nx=F::NegativeX,py=F::PositiveY,
                ny=F::NegativeY,pz=F::PositiveZ,nz=F::NegativeZ;
    const std::array<F,6> faces{{px,nx,py,ny,pz,nz}};
    for (unsigned k=0;k<faces.size();++k)
    {
        CHECK(static_cast<unsigned>(faces[k])==k);
        const auto m=(std::numeric_limits<double>::max)();
        for (double s : {(std::numeric_limits<double>::denorm_min)(), 1.0, 6371000.0, m})
        {
            const auto a=k%2 ? -s:s;
            V v{k/2==0?a:0.0,k/2==1?a:0.0,k/2==2?a:0.0};
            for (auto prev:faces) Expect(v,prev,faces[k]);
            Expect(v,{},faces[k]);
        }
    }
    for (double x : {-1.,1.})
        for (double y : {-1.,1.})
            for (double z : {-1.,1.})
            {
                const V v{x,y,z};
                const F winner=z>0 ? pz:(x>0 ? px:nx);
                Expect(v,{},winner);
                Expect(v,(x>0 ? px:nx),x>0?px:nx);
                Expect(v,(y>0 ? py:ny),y>0?py:ny);
                Expect(v,(z>0 ? pz:nz),z>0?pz:nz);
            }

    // Alternating around the diagonal never changes a committed refinement.
    auto current=px;
    for (int i=0;i<500;++i)
    {
        CHECK(P::Select({100.,i%2 ? 101. : 99.,0.},current,current));
        CHECK(current==px);
    }
    Expect({1,1.5,0},px,py);
    Expect({1.1,1,0},py,py);
    Expect({1.5,1,0},py,px);
    Expect({0,-1,1}, {},pz);
    Expect({1,1,-0.0}, {},px);

    auto out=nz;
    const double nan=(std::numeric_limits<double>::quiet_NaN)(), inf=(std::numeric_limits<double>::infinity)();
    for (V bad : {V{},V{-0.0,0.0,-0.0},V{0,nan,1},V{inf,0,1},V{1,0,-inf}})
    {
        CHECK(!P::Select(bad,nz,out));
        CHECK(out==nz);
    }
    CHECK(!P::Select({0,2,0},static_cast<F>(37),out));
    CHECK(out==nz);
    std::printf("planet_cube_focus: %u checks passed\n",checks);
}
