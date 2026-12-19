// Replacement geometry is tested from ONE camera, not two TSR exposures.
#include "../source/rendering/field/planetnestedearthlod.h"
#include "../source/rendering/field/planetnestedearth.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cfenv>
#include <cstdio>
#if defined(__SSE2__)
#include <xmmintrin.h>
#endif
#include <cstdlib>
#include <limits>
#include <random>
#include <vector>
namespace N=UnifiedField::PlanetNestedEarthLod;
using V=UnifiedField::Vec3;
using Pair=N::TrianglePair;
struct Point{long double x,y,z;};
static void check(bool ok,int line){if(!ok){std::fprintf(stderr,"planet handoff failed line %d\n",line);std::exit(1);}}
#define CHECK(x) check(static_cast<bool>(x),__LINE__)
static Point sample(const std::array<V,3>& t,long double a,long double b)
{
    const auto c=1-a-b;
    return {a*t[0].x+b*t[1].x+c*t[2].x, a*t[0].y+b*t[1].y+c*t[2].y, a*t[0].z+b*t[1].z+c*t[2].z};
}
static long double observed(const Pair& p,long double a,long double b,N::Lens lens)
{
    const auto u=sample(p.displayed,a,b),v=sample(p.candidate,a,b);
    return std::max(std::fabs((u.x/u.z-v.x/v.z)*lens.focalXPixels),std::fabs((u.y/u.z-v.y/v.z)*lens.focalYPixels));
}
// Actual clipped leaf correspondence: the 4 fine triangles of one interior
// coarse triangle. Radial projection of their corners to the displayed plane
// partitions that plane. Within each pair, interpolate matching corners; no
// assumption that nonlinear radial intersection is affine over the interior.
namespace E=UnifiedField::PlanetNestedEarth;
namespace G=UnifiedField::PlanetPreviewGeometry;
using Tri=std::array<V,3>;
static V sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static double dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static V mul(V a,double m){return {a.x*m,a.y*m,a.z*m};}
static double area(Tri t){auto n=cross(sub(t[1],t[0]),sub(t[2],t[0]));return .5*std::hypot(n.x,n.y,n.z);}
static std::vector<Tri> interior(unsigned levels)
{
    E::Request q;q.coarseCells=8;q.levels=levels;q.focusFace=E::Face::NegativeZ;
    E::Result m;CHECK(E::Build(m,q)==E::Status::Ok);
    const auto f=m.faces[static_cast<unsigned>(q.focusFace)];std::vector<Tri> tris;
    for(unsigned i=f.firstIndex;i<f.firstIndex+f.indexCount;i+=3)
    {
        bool contained=true;Tri t{};
        for(unsigned k=0;k<3;++k)
        {
            const auto p=m.mesh.vertices[m.mesh.indices[i+k]].position;
            const auto u=p.x/p.z,v=-p.y/p.z;
            contained=contained&&v>=-1.e-12&&v<=u+1.e-12&&u<=.25+1.e-12;
            t[k]=mul({p.x,p.y,p.z},G::MetresPerSceneUnit);
        }
        if(contained)tris.push_back(t);
    }
    return tris;
}
static void actualLeaf(N::Lens lens)
{
    const auto coarse=interior(0),fine=interior(1);CHECK(coarse.size()==1&&fine.size()==4);
    const auto tri=coarse[0];const auto n=cross(sub(tri[1],tri[0]),sub(tri[2],tri[0]));
    std::array<Pair,4> base{};
    double covered=0;
    for(unsigned i=0;i<4;++i)
    {
        auto& p=base[i];p.candidate=fine[i];
        for(unsigned k=0;k<3;++k){const auto v=p.candidate[k];p.displayed[k]=mul(v,dot(n,tri[0])/dot(n,v));}
        covered+=area(p.displayed);
    }
    CHECK(std::abs(covered/area(tri)-1.0)<1.e-12);
    const auto estimate=[&](double altitude)
    {
        auto pairs=base;const auto cz=-G::EarthSurfaceWindow.radius-altitude;
        for(auto& p:pairs){for(auto& v:p.displayed)v.z-=cz;for(auto& v:p.candidate)v.z-=cz;}
        N::Decision d;CHECK(N::Assess(pairs,lens,4,d)==N::Status::Ok);
        for(const auto& p:pairs)for(unsigned a=0;a<=32;++a)for(unsigned b=0;b<=32-a;++b)
            CHECK(observed(p,a/32.L,b/32.L,lens)<=d.maxAxisPixels);
        return d;
    };
    const auto orbit=estimate(4500000),lower=estimate(400000);
    std::printf("actual N8 L0->1 single affected leaf: 4500km %.6f px, 400km %.6f px (max-axis upper bounds)\n",
                orbit.maxAxisPixels,lower.maxAxisPixels);
    CHECK(orbit.certified&&!lower.certified);
}
int main()
{
    N::Lens lens{500,640,0.1};
    const std::array<V,3> old{{{-10,0,10},{10,0,10},{0,10,10}}};
    Pair same{old,old};
    N::Bound r{91};
    CHECK(N::Evaluate(same,lens,r)==N::Status::Ok&&r.maxAxisPixels==0);
    const auto savedRound=std::fegetround();
    if(std::fesetround(FE_DOWNWARD)==0)
    {
        CHECK(N::Evaluate(same,lens,r)==N::Status::UnsupportedMath);
        CHECK(std::fesetround(savedRound)==0);
    }
#if defined(__SSE2__)
    const auto savedMxcsr=_mm_getcsr();
    _mm_setcsr(savedMxcsr|0x8000u); // FTZ set, identical corners must still fail closed.
    CHECK(N::Evaluate(same,lens,r)==N::Status::UnsupportedMath);
    _mm_setcsr(savedMxcsr);
#endif
    Pair shifted=same;
    for(auto& x:shifted.candidate){x.x+=0.5;x.y-=0.25;}
    CHECK(N::Evaluate(shifted,lens,r)==N::Status::Ok&&r.maxAxisPixels>=25&&r.maxAxisPixels<25.00001);
    Pair twist=same;twist.candidate[0]={-100,0,100};
    CHECK(observed(twist,1,0,lens)==0&&observed(twist,0,1,lens)==0&&observed(twist,0,0,lens)==0);
    CHECK(observed(twist,0.5,0.5,lens)>400);
    CHECK(N::Evaluate(twist,lens,r)==N::Status::Ok&&r.maxAxisPixels>=observed(twist,0.5,0.5,lens));
    actualLeaf(lens);
    std::array<Pair,2> patches{same,shifted};
    N::Decision d{};CHECK(N::Assess(patches,lens,26,d)==N::Status::Ok&&d.certified&&d.worstPair==1);
    CHECK(N::Assess(patches,lens,24,d)==N::Status::Ok&&!d.certified);
    d={19,20,true};patches[1].candidate[0].z=0.01;
    CHECK(N::Assess(patches,lens,24,d)==N::Status::NearClip&&d.worstPair==19&&d.maxAxisPixels==20&&d.certified);
    CHECK(N::Assess({},lens,1,d)==N::Status::InvalidInput);
    CHECK(N::Evaluate(same,{0,1,.1},r)==N::Status::InvalidInput);
    Pair bad=same;bad.candidate[1].x=std::numeric_limits<double>::quiet_NaN();
    CHECK(N::Evaluate(bad,lens,r)==N::Status::InvalidInput);
    auto giant=shifted;giant.displayed[1].x=std::numeric_limits<double>::max();
    CHECK(N::Evaluate(giant,lens,r)==N::Status::OutOfRange);
    // Independent densely sampled barycentric evidence over varying aspect and off-axis/near cases.
    std::mt19937_64 gen(197533u);
    std::uniform_real_distribution<double> xy(-7,9),z(.11,12),fl(0.1,2100);
    unsigned samples=0;
    for(unsigned n=0;n<512;++n)
    {
        Pair p;for(auto& x:p.displayed)x={xy(gen),xy(gen),z(gen)};
        for(auto& x:p.candidate)x={xy(gen),xy(gen),z(gen)};
        auto view=N::Lens{fl(gen),fl(gen),.1};CHECK(N::Evaluate(p,view,r)==N::Status::Ok);
        for(unsigned a=0;a<=32;++a)for(unsigned b=0;b<=32-a;++b)
        {CHECK(observed(p,a/32.0L,b/32.0L,view)<=r.maxAxisPixels);++samples;}
    }
    std::printf("planet nested LOD correspondence bound PASS: %u independent samples\n",samples);
}
