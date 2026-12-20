#include "rendering/field/gaussian4d.h"
#include <cstdio>
#include <cstdlib>

namespace G=UnifiedField::Gaussian4D;
using UnifiedField::Vec3;
static unsigned n;
#define CHECK(x) do{++n;if(!(x)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#x);std::exit(1);}}while(false)
static bool Near(double a,double b,double eps=1.e-11){return std::abs(a-b)<=eps;}

int main()
{
    const G::Primitive p{{6371000.,2.,4.},{.025,-.4,.8},{.01,.05,.25},{2.,.3,.1},1.e11,2.,.8};
    G::Slice s{};
    CHECK(G::Evaluate(p,p.meanTime,s) && s.extinction==.8 && s.weight==1.);
    CHECK(s.center.x==p.center.x && s.spatialSigma.z==.25 && s.color.x==2.);
    CHECK(G::Evaluate(p,p.meanTime+2.,s));
    CHECK(Near(s.center.y,1.2) && Near(s.center.z,5.6));
    CHECK(Near(s.center.x-p.center.x,.05,9.e-10));
    CHECK(Near(s.weight,std::exp(-.5)) && Near(s.extinction,.8*std::exp(-.5)));
    CHECK(G::Evaluate(p,p.meanTime-2.,s) && Near(s.center.y,2.8) && Near(s.weight,std::exp(-.5)));
    for(int i=-400;i<=400;++i)
    {
        const double t=p.meanTime+.02*i;
        CHECK(G::Evaluate(p,t,s));
        const double z=std::abs((t-p.meanTime)/p.sigmaTime);
        const double u=std::clamp(z-3.,0.,1.);
        const double reference=std::exp(-.5*z*z)*(1.-u)*(1.-u)*(1.+2.*u);
        CHECK(Near(s.weight,reference) && Near(s.extinction,.8*reference));
    }
    CHECK(G::Evaluate(p,p.meanTime+8.,s) && s.extinction==0. && s.weight==0.);
    CHECK(G::Evaluate(p,p.meanTime-8.,s) && s.extinction==0.);
    CHECK(G::Evaluate(p,p.meanTime+7.99,s) && s.extinction>0. && s.extinction<1.e-7);
    CHECK(G::Evaluate(p,p.meanTime+.125,s));
    const auto saved=s;
    auto q=p;q.sigmaTime=0.;
    CHECK(!G::Evaluate(q,p.meanTime,s) && s.extinction==saved.extinction && s.center.x==saved.center.x);
    q=p;q.spatialSigma.x=-1.;
    CHECK(!G::Evaluate(q,p.meanTime,s));
    q=p;q.color.y=-1.;
    CHECK(!G::Evaluate(q,p.meanTime,s));
    CHECK(!G::Evaluate(p,std::numeric_limits<double>::infinity(),s));
    q=p;q.extinction=0.;
    CHECK(G::Evaluate(q,p.meanTime,s) && s.extinction==0.);
    G::Covariance4 a{};
    CHECK(G::JointCovariance(p,a));
    CHECK(Near(a[3][3],4.) && Near(a[0][3],.1) && Near(a[1][3],-1.6) && Near(a[2][3],3.2));
    for(unsigned i=0;i<4;++i)
        for(unsigned j=0;j<4;++j) CHECK(a[i][j]==a[j][i]);
    const double sigma[]{.01,.05,.25};
    for(unsigned i=0;i<3;++i)
        for(unsigned j=0;j<3;++j)
            CHECK(Near(a[i][j]-a[i][3]*a[j][3]/a[3][3],i==j?sigma[i]*sigma[i]:0.));
    q=p;q.velocity={};
    CHECK(G::JointCovariance(q,a) && a[0][3]==0. && a[1][3]==0. && a[2][3]==0.);
    q=p;q.spatialSigma.x=std::numeric_limits<double>::max();
    CHECK(!G::Valid(q) && !G::JointCovariance(q,a) && a[1][3]==0.);
    std::printf("gaussian4d: %u checks, nonzero xyz-time covariance and symmetric fade\n",n);
}
