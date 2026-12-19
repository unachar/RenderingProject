#include "rendering/field/gaussian4doptics.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace G=UnifiedField::Gaussian4D;
namespace O=UnifiedField::Gaussian4DOptics;
using UnifiedField::Vec3;
static int checks=0;
#define CHECK(q) do { ++checks; if (!(q)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#q); std::exit(1); } } while(false)
static bool Close(double a,double b,double rel=3.e-11)
{
    return std::abs(a-b)<=rel*(std::max)(std::abs(a),std::abs(b));
}
// Independent composite Simpson quadrature: pointwise 3-D density only; no ray projection.
static double Reference(const G::Slice& s,Vec3 e,Vec3 d,double a,double b)
{
    constexpr int n=32768;
    double sum=0,correction=0;
    for(int i=0;i<=n;++i)
    {
        const double u=a+(b-a)*(static_cast<double>(i)/n);
        const double x=std::fma(d.x,u,e.x-s.center.x)/s.spatialSigma.x;
        const double y=std::fma(d.y,u,e.y-s.center.y)/s.spatialSigma.y;
        const double z=std::fma(d.z,u,e.z-s.center.z)/s.spatialSigma.z;
        const double sample=s.extinction*std::exp(-.5*(x*x+y*y+z*z));
        const double v=(i==0 || i==n?1:(i%2?4:2))*sample-correction,t=sum+v;
        correction=(t-sum)-v;sum=t;
    }
    return ((b-a)/(3*n))*sum;
}
static O::Result Run(const G::Slice& s,Vec3 e,Vec3 d,double a,double b)
{
    O::Result r{};
    CHECK(O::Integrate(s,e,d,a,b,r));
    CHECK(std::isfinite(r.tau) && r.tau>=0 && r.transmittance>=0 && r.transmittance<=1);
    CHECK(r.transmittance==std::exp(-r.tau));
    return r;
}
int main()
{
    G::Slice s{{0,0,0},{1,1,1},{1,.5,.2},.75,.5};
    constexpr Vec3 d{1,0,0};
    constexpr double sqrtTwoPi=2.5066282746310005024;
    const auto all=Run(s,{-12,0,0},d,0,24), half=Run(s,{-12,0,0},d,0,12);
    CHECK(Close(all.tau,s.extinction*sqrtTwoPi)); CHECK(Close(all.tau,2*half.tau));
    CHECK(Close(Run(s,{-12,2,0},d,0,24).tau,all.tau*std::exp(-2.)));
    const auto front=Run(s,{-12,0,0},d,0,6), back=Run(s,{-12,0,0},d,6,24);
    CHECK(front.tau>0 && front.tau<half.tau*1.e-8);
    CHECK(Close(front.tau+back.tau,all.tau));CHECK(Close(front.transmittance*back.transmittance,all.transmittance));
    for(double start:{-15.,-8.,-3.,-.4,0.,.27,4.,9.,17.,24.,31.})
        for(double span:{1.e-11,.002,.35,2.})
        {
            const Vec3 eye{start,.2,-.3};
            const auto r=Run(s,eye,d,0,span);
            CHECK(Close(r.tau,Reference(s,eye,d,0,span),8.e-11));
        }
    s={{6371000.,-6371000.,8000000.},{.018,.06,.11},{.4,.5,.7},2.1,.3};
    const Vec3 eye{s.center.x-.12,s.center.y+.18,s.center.z-.3},dir{2./7,-3./7,6./7};
    const auto scene=Run(s,eye,dir,0,.6);
    CHECK(Close(scene.tau,Reference(s,eye,dir,0,.6)));
    const auto clipped=Run(s,eye,dir,.05,.39);CHECK(Close(clipped.tau,Reference(s,eye,dir,.05,.39)));
    const auto tiny=Run(s,eye,dir,.04,.04);CHECK(tiny.tau==0 && tiny.transmittance==1);
    CHECK(Run({},eye,d,0,1).tau==0);
    s.center={0,0,0};s.spatialSigma={1.e18,1.e5,1.e10};
    CHECK(Close(Run(s,{0,0,0},d,0,.001).tau,.001*s.extinction));
    s.spatialSigma={1.e-13,5.e-2,3.e-2};
    CHECK(Close(Run(s,{-1,0,0},d,0,2).tau,sqrtTwoPi*s.spatialSigma.x*s.extinction));
    s.spatialSigma={1,1,1};s.extinction=1.e300;
    CHECK(Close(Run(s,{0,40,0},d,0,10).tau,std::exp(std::log(1.e300)-800+std::log(sqrtTwoPi*.5)),2.e-12));
    const auto farTail=Run(s,{40,0,0},d,0,1);
    CHECK(Close(farTail.tau,9.163966118698460e-50,2.e-12));
    CHECK(Run(s,{80,0,0},d,0,1).tau==0);
    const G::Primitive p{{0,0,1},{.5,0,0},{.2,.5,.6},{1,.5,.25},1.e8,1.,2.};
    G::Slice sl{};
    CHECK(G::Evaluate(p,p.meanTime,sl));
    const auto peak=Run(sl,{0,0,0},{0,0,1},0,2);
    CHECK(G::Evaluate(p,p.meanTime+1,sl));
    const auto drift=Run(sl,{0,0,0},{0,0,1},0,2);
    CHECK(Close(drift.tau/peak.tau,std::exp(-.5-.5*2.5*2.5)));
    CHECK(G::Evaluate(p,p.meanTime+4,sl));
    CHECK(Run(sl,{0,0,0},{0,0,1},0,2).transmittance==1.);
    // Symmetry and quadrature across oblique, non-axis-aligned rays.
    s={{.06,-.14,.19},{.2,.37,.81},{.4,.7,.2},.62,1.};
    for (int i=1;i<=28;++i)
    {
        Vec3 ray{std::cos(1.37*i),std::sin(.97*i),std::cos(.56*i)};
        const double mag=std::hypot(ray.x,ray.y,ray.z);
        ray={ray.x/mag,ray.y/mag,ray.z/mag};
        Vec3 e{-.61*ray.x+.18,-.61*ray.y-.04,-.61*ray.z+.09};
        const auto fwd=Run(s,e,ray,.01,1.2);
        CHECK(Close(fwd.tau,Reference(s,e,ray,.01,1.2)));
        const Vec3 end{e.x+1.2*ray.x,e.y+1.2*ray.y,e.z+1.2*ray.z};
        CHECK(Close(fwd.tau,Run(s,end,{-ray.x,-ray.y,-ray.z},0,1.19).tau));
    }
    const double nan=std::numeric_limits<double>::quiet_NaN(),inf=std::numeric_limits<double>::infinity();
    O::Result sentinel{47.,.25};
    auto reject=[&](const G::Slice& p,Vec3 e,Vec3 v,double a,double b){
        CHECK(!O::Integrate(p,e,v,a,b,sentinel)); CHECK(sentinel.tau==47. && sentinel.transmittance==.25);};
    reject(s,eye,d,2,1);reject(s,eye,d,-1,1);reject(s,eye,d,0,inf);
    reject(s,eye,{2,0,0},0,1);reject(s,{nan,0,0},d,0,1);
    auto bad=s;bad.spatialSigma.y=0;reject(bad,eye,d,0,1);
    bad=s;bad.extinction=nan;reject(bad,eye,d,0,1);
    bad=s;bad.color.x=-1;reject(bad,eye,d,0,1);
    bad=s;bad.spatialSigma.x=std::numeric_limits<double>::denorm_min();reject(bad,eye,d,0,1);
    bad=s;bad.spatialSigma={100,100,100};bad.extinction=(std::numeric_limits<double>::max)();
    reject(bad,{0,0,0},d,0,10);
    std::printf("gaussian4d optics: %d checks passed\n",checks);
}
