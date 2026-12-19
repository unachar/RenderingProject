#include "../source/rendering/field/gaussian4dpack.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace P = UnifiedField::Gaussian4DPack;
namespace G = UnifiedField::Gaussian4D;
using UnifiedField::Vec3;
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::fprintf(stderr, "Gaussian4D pack line %d: %s\n", __LINE__, #x); std::exit(1); } } while(false)
using Floats = std::array<float,16>;
static Floats words(P::Record x) { return std::bit_cast<Floats>(x); }

int main()
{
    constexpr double earth=6371000, epoch=1.e12;
    Vec3 eye{earth+.5,-earth,16};
    G::Primitive p;
    p.center={eye.x+.0625,eye.y-.015625,eye.z+.0078125}; p.velocity={.25,-1,0};
    p.spatialSigma={.0625,.03125,.015625}; p.color={.125,2,3}; p.extinction=1.5;
    p.meanTime=epoch+.03125; p.sigmaTime=.125;
    std::array src{p,p}; std::vector<P::Record> out;
    CHECK(P::Pack(src,eye,epoch,out,128)==P::Status::Ok && out.size()==2);
    CHECK((words(out[0])==Floats{.0625f,-.015625f,.0078125f,.03125f,.25f,-1,0,.125f,
                               .0625f,.03125f,.015625f,1.5f,.125f,2,3,0}));
    CHECK(float(p.center.x)-float(eye.x)!=out[0].x && float(p.meanTime)-float(epoch)!=out[0].meanTime);
    for(int tick=-4; tick<=4; ++tick)
    {
        float now=100;
        const double t=p.meanTime+tick*p.sigmaTime;
        CHECK(P::PackTime(t,epoch,p.sigmaTime,now)==P::Status::Ok);
        const auto& row=out.front(); const float dt=now-row.meanTime;
        CHECK(row.x+row.vx*dt==p.center.x-eye.x+p.velocity.x*(t-p.meanTime));
        CHECK(row.y+row.vy*dt==p.center.y-eye.y+p.velocity.y*(t-p.meanTime));
    }
    const auto before=words(out.back()); const auto* ptr=out.data();
    const auto reject=[&](G::Primitive q,Vec3 camera,double base,std::size_t budget,P::Status expected) {
        std::array samples{p,q};
        CHECK(P::Pack(samples,camera,base,out,budget)==expected);
        CHECK(out.data()==ptr && out.size()==2 && words(out[0])==before && words(out[1])==before);
    };
    auto q=p; q.spatialSigma.y=0; reject(q,eye,epoch,128,P::Status::InvalidInput);
    q=p; q.color.z=-1; reject(q,eye,epoch,128,P::Status::InvalidInput);
    q=p; q.velocity.x=std::numeric_limits<double>::quiet_NaN(); reject(q,eye,epoch,128,P::Status::InvalidInput);
    q=p; q.center.x+=1.e9; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    q=p; q.spatialSigma.y=1.e-14; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    q=p; q.meanTime+=1.e8; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    q=p; q.velocity.x=1.e10; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    q=p; q.extinction=1.e100; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    q=p; q.velocity.z=1.e-44; reject(q,eye,epoch,128,P::Status::PrecisionLoss);
    reject(p,eye,epoch,127,P::Status::BudgetExceeded);
    reject(p,eye,std::numeric_limits<double>::quiet_NaN(),128,P::Status::InvalidInput);
    reject(p,{0,std::numeric_limits<double>::infinity(),0},epoch,128,P::Status::InvalidInput);
    // Independent stressors: sweep loses FP32 spatial resolution even with local epochs;
    // an off-centre epoch can resolve the envelope but not a moving subpixel feature.
    q=p; q.center={}; q.meanTime=0; q.velocity={1.e8,0,0}; q.sigmaTime=1;
    CHECK(P::Pack(std::span<const G::Primitive>{&q,1},{},0,out)==P::Status::PrecisionLoss);
    q.velocity.x=64; q.meanTime=4096; q.spatialSigma.x=.03125;
    CHECK(P::Pack(std::span<const G::Primitive>{&q,1},{},0,out)==P::Status::PrecisionLoss);
    CHECK(P::Pack(std::span<const G::Primitive>{&q,1},{},4096,out)==P::Status::Ok);
    float keep=123;
    CHECK(P::PackTime(epoch+5,0,.125,keep)==P::Status::PrecisionLoss && keep==123);
    CHECK(P::PackTime(0,0,0,keep)==P::Status::InvalidInput && keep==123);
    CHECK(P::PackTime(epoch,epoch,1.e-9,keep)==P::Status::PrecisionLoss && keep==123);
    std::vector<G::Primitive> max(P::MaxRecords+1,p);
    CHECK(P::Pack(max,eye,epoch,out,P::MaxBytes+64)==P::Status::BudgetExceeded);
    CHECK(P::Pack(std::span<const G::Primitive>{max}.first(P::MaxRecords),eye,epoch,out)==P::Status::Ok);
    CHECK(out.size()==65536 && P::MaxBytes==4*1024*1024 && words(out.back())==before);
    CHECK(P::Pack({},eye,epoch,out,0)==P::Status::Ok && out.empty());
    std::printf("Gaussian4D pack: %u checks, exact Earth/clock rebasing and 4 MiB budget\n",checks);
}
