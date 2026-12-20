#include "../source/rendering/field/planetfieldsplatdraw.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace D = UnifiedField::PlanetFieldSplatDraw;
namespace S = UnifiedField::PlanetFieldSplat;
using UnifiedField::Vec3;

static unsigned checks;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::fprintf(stderr,"planet splat draw failed at %d: %s\n", __LINE__, #expr); std::exit(1); } } while(false)
using Words = std::array<std::uint32_t,8>;
static Words bits(const D::GpuSplat& p) { return std::bit_cast<Words>(p); }

int main()
{
    constexpr double r=6371000.;
    const Vec3 camera{r+.125,-r-.25,r+.5};
    const double oneOverRoot3=1/std::sqrt(3.);
    std::vector<S::Splat> src{
        {{r+.126953125,-r-.25390625,r+.515625},{0,1,0},.03125,0xfedcba98u},
        {{r+.75,-r-1.25,r+1.5},{-oneOverRoot3,oneOverRoot3,oneOverRoot3},.5,17}
    };
    std::vector<D::GpuSplat> out;
    CHECK(D::Pack(src,camera,out,64)==D::Status::Ok);
    CHECK(out.size()==2);
    CHECK((bits(out[0])==Words{std::bit_cast<unsigned>(.001953125f),std::bit_cast<unsigned>(-.00390625f),
        std::bit_cast<unsigned>(.015625f),std::bit_cast<unsigned>(.03125f),0,0x3f800000u,0,0xfedcba98u}));
    CHECK(static_cast<float>(src[0].center.x)-static_cast<float>(camera.x)!=out[0].x);
    CHECK(out[1].material==17 && out[1].nx<0 && out[1].ny>0 && out[1].nz>0);
    CHECK(std::abs(std::hypot(out[1].nx,out[1].ny,out[1].nz)-1)<1.e-6);
    const auto before=out;
    CHECK(D::Pack(src,{camera.x+.25,camera.y,camera.z},out,64)==D::Status::Ok);
    CHECK(out[0].x==before[0].x-.25f && out[1].x==before[1].x-.25f);
    const auto current=out;
    const auto* const oldData=out.data();
    const auto expectReject=[&](auto values,Vec3 cam,std::size_t budget,D::Status expected)
    {
        CHECK(D::Pack(values,cam,out,budget)==expected);
        CHECK(out.size()==2 && out.data()==oldData && bits(out[0])==bits(current[0]) && bits(out[1])==bits(current[1]));
    };
    const auto oneBad=[&](S::Splat bad,D::Status expected)
    {
        auto lastInvalid=src;
        lastInvalid.back()=bad;
        expectReject(std::span<const S::Splat>{lastInvalid},camera,64,expected);
    };
    expectReject(std::span<const S::Splat>{src},camera,63,D::Status::BudgetExceeded);
    const double nan=std::numeric_limits<double>::quiet_NaN();
    const double inf=std::numeric_limits<double>::infinity();
    expectReject(std::span<const S::Splat>{},Vec3{nan,0,0},0,D::Status::InvalidInput);
    auto bad=src[1];
    bad.center.z=inf; oneBad(bad,D::Status::InvalidInput);
    bad=src[1]; bad.normal.x=nan; oneBad(bad,D::Status::InvalidInput);
    bad=src[1]; bad.normal={0,0,0}; oneBad(bad,D::Status::InvalidInput);
    bad=src[1]; bad.normal={1.7,0,0}; oneBad(bad,D::Status::InvalidInput);
    bad=src[1]; bad.radius=0; oneBad(bad,D::Status::InvalidInput);
    bad.radius=-1; oneBad(bad,D::Status::InvalidInput);
    bad.radius=nan; oneBad(bad,D::Status::InvalidInput);
    bad.radius=std::numeric_limits<float>::denorm_min(); oneBad(bad,D::Status::PrecisionLoss);
    bad.radius=std::numeric_limits<double>::max(); oneBad(bad,D::Status::PrecisionLoss);
    // Even identical near-global FP64 input/camera vectors cannot represent this small physical radius.
    bad=src[0]; bad.radius=1.e-11; oneBad(bad,D::Status::PrecisionLoss);
    // A far brick would lose its individual surfels after narrowing, even with finite FP32 positions.
    bad=src[0]; bad.center.x+=1.e8; oneBad(bad,D::Status::PrecisionLoss);
    const S::Splat atOrigin{{0,0,0},{0,0,-1},.0625,0};
    std::vector<S::Splat> max(D::MaxSplats+1,atOrigin);
    expectReject(std::span<const S::Splat>{max}, {}, D::MaxPackedBytes+sizeof(D::GpuSplat),D::Status::BudgetExceeded);
    CHECK(D::Pack(std::span<const S::Splat>{max}.first(D::MaxSplats),{},out)==D::Status::Ok);
    CHECK(out.size()==D::MaxSplats && out.back().nz==-1);
    CHECK(D::Pack({},camera,out,0)==D::Status::Ok && out.empty());

    // End-to-end signed field -> baked samples -> bounded GPU stream. Stable cell order across translations.
    const S::Options brick{{r,-1,0},.125,8,1024};
    auto field=[](Vec3 p) {return UnifiedField::Sample::Implicit(p.y+.25*p.z+.6,37);};
    CHECK(S::Build(brick,field,src)==S::Status::Ok && !src.empty());
    CHECK(D::Pack(src,{r,0,0},out)==D::Status::Ok && out.size()==src.size());
    for(std::size_t i=0;i<src.size();++i)
    {
        const auto p=src[i];
        CHECK(out[i].x==float(p.center.x-r) && out[i].y==float(p.center.y) && out[i].z==float(p.center.z));
        CHECK(out[i].radius==float(p.radius) && out[i].material==p.material);
    }
    std::printf("planet field splat draw: %u checks, %zu extracted samples, budget %zu bytes\n",checks,src.size(),D::MaxPackedBytes);
}
