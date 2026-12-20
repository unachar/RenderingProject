#include "rendering/field/fieldpreviewdepth.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <random>

namespace D = UnifiedField::FieldPreviewDepth;
static unsigned checks;
static void Need(bool b) { ++checks; if (!b) std::exit(1); }

template<class T> static std::array<T,4> Mul(const std::array<T,4>& p,const D::Matrix& m)
{
    std::array<T,4> q{};
    for (unsigned k=0;k<4;++k)
        for (unsigned i=0;i<4;++i)
            q[k] += p[i]*static_cast<T>(m[i][k]);
    return q;
}

int main()
{
    const D::Matrix initial{{{{1,0,0,0}},{{0,1,0,0}},{{0,0,1,0}},{{0,0,0,1}}}};
    D::Vec centre{6,-7,15};
    D::Limits cap{96,128,1.01,.015};
    std::mt19937 rng(13245);
    std::uniform_real_distribution<float> unit(-1.f,1.f);
    double biggest=0;
    for (int camera=0;camera<128;++camera)
    {
        const float theta=unit(rng)*.24f;
        D::Matrix view=initial;
        view[0][0]=std::cos(theta);view[0][2]=-std::sin(theta);
        view[2][0]=std::sin(theta);view[2][2]= std::cos(theta);
        view[3]={unit(rng)*8,unit(rng)*8,unit(rng)*4,1};
        D::Matrix proj{{{{1.3f,0,0,0}},{{0,1.5f,0,0}},{{unit(rng)*.01f,unit(rng)*.01f,0,1}},{{0,0,.125f,0}}}};
        if (camera%3 == 0)
            proj[2][2]=-.00031f; // finite reverse-Z perspective variation
        if (camera%3 == 1)
        {
            proj[2][2]=-.0078125f;proj[2][3]=0;proj[3][2]=1.001f;proj[3][3]=1;
        }
        float budget=1;
        Need(D::ProjectionAllowance(view,proj,centre,2.f,cap,budget));
        Need(budget>0 && budget<.01f);
        for (int sample=0;sample<80;++sample)
        {
            // Choose float origins with cancellation large enough to exercise
            // the ray-position allowance; retain only points in the sphere box.
            const float t=2.f+(unit(rng)+1.f)*44.f;
            const D::Vec dir{unit(rng),unit(rng),unit(rng)};
            const D::Vec wanted{centre[0]+unit(rng)*2,centre[1]+unit(rng)*2,centre[2]+unit(rng)*2};
            D::Vec origin{};
            std::array<float,4> pf{0,0,0,1};
            std::array<double,4> pd{0,0,0,1};
            bool inBudget=true;
            for (unsigned i=0;i<3;++i)
            {
                origin[i]=wanted[i]-t*dir[i];
                inBudget &= std::abs(origin[i])<=cap.rayOriginMagnitude;
                pf[i]=origin[i]+t*dir[i];
                pd[i]=double(origin[i])+double(t)*dir[i];
            }
            if (!inBudget) continue;
            const auto cf=Mul(Mul(pf,view),proj);
            const auto cd=Mul(Mul(pd,view),proj);
            const auto e=std::abs(double(cf[2]/cf[3])-cd[2]/cd[3]);
            biggest=(std::max)(biggest,e);
            Need(e<=budget && cd[3]>0);
        }
    }
    float output=7;
    D::Matrix wless=initial; wless[3][3]=0;
    Need(!D::ProjectionAllowance(initial,wless,centre,1,cap,output) && output==7);
    auto huge=cap;huge.rayOriginMagnitude=1025;
    Need(!D::ProjectionAllowance(initial,initial,centre,1,huge,output) && output==7);
    auto nan=initial;nan[0][2]=(std::numeric_limits<float>::quiet_NaN)();
    Need(!D::ProjectionAllowance(initial,nan,centre,1,cap,output) && output==7);
    Need(!D::ProjectionAllowance(initial,initial,centre,0,cap,output) && output==7);
    std::printf("Field preview depth allowance: %u checks, max observed error %.9g\n",checks,biggest);
}
