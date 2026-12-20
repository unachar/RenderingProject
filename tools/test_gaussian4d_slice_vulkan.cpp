/*
GPU readback verifier. Requires DXC with SPIR-V support, Vulkan 1.2 CPU ICD
and headers (as in test_unified_field_software_vulkan.cpp). From repo root:

set -eu
root=$PWD; shader=$root/shader/hlsl/UnifiedGaussian4DSliceCS.hlsl
dxc=${DXC:-$(command -v dxc)}
work=$(mktemp -d); cd "$work"
export XDG_CACHE_HOME=$work/cache
sed -n '/^int main() {/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > gaussian4d_harness.inc
"${CXX:-c++}" -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -I"${VULKAN_INCLUDE:-/usr/include}" \
 -I"$root/source" -I"$work" "$root/tools/test_gaussian4d_slice_vulkan.cpp" -l:libvulkan.so.1 -o test
opts=(-E main -T cs_6_0 -O3 -WX -Ges)
"$dxc" "${opts[@]}" "$shader" -Fo slice.dxil
"$dxc" "${opts[@]}" "$shader" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout \
 -fvk-t-shift 1 0 -fvk-u-shift 2 0 -Fo slice.spv
./test
*/
#include "gaussian4d_harness.inc"
#include "rendering/field/gaussian4dpack.h"

namespace SpacetimeSliceTest {
struct Record { F4 centerTime,velocitySigmaT,spatialSigmaPeak,color; };
struct Slice { F4 centerPeak,sigma,color; };
struct Request { float time; uint32_t count,pad[2]; };
static_assert(sizeof(Record)==64 && sizeof(Slice)==48 && sizeof(Request)==16);
constexpr uint32_t limit=65536;
constexpr uint32_t capacity=limit+5;
constexpr float nan=std::numeric_limits<float>::quiet_NaN();
constexpr float inf=std::numeric_limits<float>::infinity();
using Reference=std::array<double,12>;

Reference At(const Record& r,double time) {
    Reference ref{};
    const double st=r.velocitySigmaT[3],peak=r.spatialSigmaPeak[3];
    if (!std::isfinite(time) || !std::isfinite(r.centerTime[3]) ||
        !std::isfinite(st) || st<=0 || !std::isfinite(peak) || peak<=0) return {};
    const double d=time-r.centerTime[3], z=std::abs(d)/st;
    if(z>=4 || std::abs(d)>std::numeric_limits<float>::max()) return {};
    for (unsigned k=0;k<3;++k) {
        const double move=r.velocitySigmaT[k]*d;
        ref[k]=r.centerTime[k]+move;
        if(!std::isfinite(ref[k]) || std::abs(ref[k])>std::numeric_limits<float>::max() ||
           !std::isfinite(r.spatialSigmaPeak[k]) || r.spatialSigmaPeak[k]<=0 ||
           !std::isfinite(r.color[k]) || r.color[k]<0) return {};
        ref[4+k]=r.spatialSigmaPeak[k]; ref[8+k]=r.color[k];
    }
    const double f=std::clamp(z-3.,0.,1.);
    ref[3]=peak*std::exp(-0.5*z*z)*(1-f*f*(3-2*f));
    return ref;
}

Record Build(uint32_t i) {
    Record r{{2.5f,-3,5,0},{1.5f,-.75f,2,1},{.25f,1.75f,4,.9f},{.4f,2.f,0.f,nan}};
    switch(i%40) {
    case 0: break; // Joint with a nonzero off-diagonal x-t covariance.
    case 1: r.velocitySigmaT={0,0,0,2}; break;
    case 2: r.centerTime[3]=8; break;
    case 3: r.velocitySigmaT[3]=.25f; break;
    case 4: r.spatialSigmaPeak[3]=0; break;
    case 5: r.color[0]=nan; break;
    case 6: r.centerTime[3]=inf; break;
    case 7: r.velocitySigmaT[1]=nan; break;
    case 8: r.velocitySigmaT[3]=0; break;
    case 9: r.velocitySigmaT[3]=-1; break;
    case 10: r.spatialSigmaPeak[1]=-1; break;
    case 11: r.centerTime[0]=nan; break;
    case 12: r.spatialSigmaPeak[3]=inf; break;
    case 13: r.velocitySigmaT[0]=std::numeric_limits<float>::max(); break;
    case 14: r.color[2]=-1.f; break;
    case 15: r.spatialSigmaPeak[2]=nan; break;
    case 16: r.spatialSigmaPeak[3]=-1; break;
    default:
        r.centerTime[3]=(int(i%23)-11)*.125f;
        r.velocitySigmaT[0]=(int(i%51)-25)*.25f;
        r.velocitySigmaT[3]=.25f+(i%11)*.375f;
        r.spatialSigmaPeak[3]=.01f+(i%47)*.5f;
        r.color[1]=float(i%255)/30.f;
    }
    return r;
}

void Run(Harness& h) {
    Buffer cb,src,dst;
    h.Alloc(cb,sizeof(Request)); h.Alloc(src,capacity*sizeof(Record)); h.Alloc(dst,capacity*sizeof(Slice));
    for (uint32_t i=0;i<capacity;++i) src.As<Record>()[i]=Build(i);
    h.Bind(0,cb);
    auto p=h.Compile("slice.spv","main");
    uint32_t submissions=0;
    uint64_t checked=0,tail=0;
    double maxOrdinaryCenterError=0,maxPeakError=0;
    const auto run=[&](float t,uint32_t want,uint32_t nIn,uint32_t nOut,uint32_t dispatched) {
        h.Bind(1,src,nIn*sizeof(Record)); h.Bind(2,dst,nOut*sizeof(Slice));
        *cb.As<Request>()={t,want,{0,0}}; Harness::Fill(dst,0xcc);
        h.Dispatch({{p,dispatched}});
        const uint32_t active=std::min({want,nIn,nOut,limit,dispatched*64});
        for (uint32_t i=0;i<active;++i) {
            const Reference ref=At(src.As<Record>()[i],t);
            const Slice& actual=dst.As<Slice>()[i];
            float a[12]; std::memcpy(a,&actual,sizeof a);
            for (unsigned k=0;k<12;++k) {
                const double err=std::abs(a[k]-ref[k]);
                const double tol=ref[k]==0 || k>=4?0:
                    (k==3? 2.e-6*std::abs(ref[k])+3.e-9*src.As<Record>()[i].spatialSigmaPeak[3] : 2.e-6*std::abs(ref[k])+2.e-6);
                if (!(err<=tol)) throw std::runtime_error("Parity at time "+std::to_string(t)+
                    " index "+std::to_string(i)+" component "+std::to_string(k)+" actual "+
                    std::to_string(a[k])+" expected "+std::to_string(ref[k]));
                if (k<3 && std::abs(ref[k])<1.e6) maxOrdinaryCenterError=std::max(maxOrdinaryCenterError,err);
                if (k==3) maxPeakError=std::max(maxPeakError,err);
            }
        }
        const unsigned char* bytes=dst.As<unsigned char>();
        const size_t used=active*sizeof(Slice);
        Require(std::all_of(bytes+used,bytes+capacity*sizeof(Slice),[](unsigned char x){return x==0xcc;}),
            "Output tail changed despite descriptor range, count or dispatch bound");
        ++submissions; checked+=active; tail+=capacity*sizeof(Slice)-used;
    };
    for(float t:{-4.001f,-4.f,-3.999f,-3.5f,-3.f,-.75f,0.f,.75f,3.f,3.5f,3.999f,4.f,4.001f,nan,inf})
        run(t,151,151,157,3);
    run(0,0,3,3,1);
    run(0,150,21,55,3); // Input SRV shorter than count and output.
    run(0,150,55,21,3); // Output UAV shorter than count and input.
    run(.25f,151,151,151,1); // Underdispatch, no stale-slot writes.
    run(.25f,0xffffffffu,capacity,capacity,1025); // Exactly 65536 mutable slots.
    std::printf("4D slice: %u software dispatches, %llu records vs FP64, %llu sentinel bytes; "
        "max center error (<1e6 m) %.5g m, max weighted peak error %.5g\n",submissions,
        static_cast<unsigned long long>(checked),static_cast<unsigned long long>(tail),
        maxOrdinaryCenterError,maxPeakError);

    // Production host ABI and absolute (Earth-scale, absolute epoch) slice,
    // not a fixture-shaped CPU struct. Repeat after seek to verify stateless output.
    namespace G=UnifiedField::Gaussian4D;
    namespace P=UnifiedField::Gaussian4DPack;
    constexpr double epoch=1.e12;
    const UnifiedField::Vec3 camera{6371000.5,-6371000.0,4194304.0};
    G::Primitive g;
    g.center={camera.x+.0625,camera.y-.015625,camera.z+.0078125};
    g.meanTime=epoch+.03125; g.velocity={1.25,-.75,.5};
    g.spatialSigma={.03125,.125,.25}; g.sigmaTime=.125; g.extinction=3; g.color={.75,.125,1.5};
    std::array<G::Primitive,2> prim{g,g};
    prim[1].center.x-=1.5; prim[1].meanTime-=.0625; prim[1].velocity={0,0,0};
    std::vector<P::Record> packed;
    Require(P::Pack(prim,camera,epoch,packed)==P::Status::Ok && packed.size()==prim.size(),
            "Production pack rejected test fixture");
    static_assert(sizeof(P::Record)==sizeof(Record));
    std::memcpy(src.data,packed.data(),sizeof(P::Record)*packed.size());
    h.Bind(1,src,sizeof(P::Record)*packed.size()); h.Bind(2,dst,sizeof(Slice)*3);
    std::array<Slice,2> anchor{};
    const std::array<double,8> offsets{0.,.125,.4375,.5,-.125,-.4375,-.5,0.};
    for (size_t step=0;step<offsets.size();++step) {
        const double now=g.meanTime+offsets[step];
        float timeRel{};
        Require(P::PackTime(now,epoch,g.sigmaTime,timeRel)==P::Status::Ok,"PackTime lost precision");
        *cb.As<Request>()={timeRel,2u,{0,0}};
        Harness::Fill(dst,0xcc); h.Dispatch({{p,1}});
        for (size_t i=0;i<prim.size();++i) {
            G::Slice ref;
            Require(G::Evaluate(prim[i],now,ref),"Production CPU reference rejected record");
            const bool live=ref.extinction>0;
            const Reference oracle{
                live?ref.center.x-camera.x:0.,live?ref.center.y-camera.y:0.,live?ref.center.z-camera.z:0.,
                ref.extinction,ref.spatialSigma.x,ref.spatialSigma.y,ref.spatialSigma.z,0.,
                ref.color.x,ref.color.y,ref.color.z,0.};
            float fields[12]; std::memcpy(fields,&dst.As<Slice>()[i],sizeof fields);
            for (unsigned k=0;k<12;++k)
                Require(std::abs(fields[k]-oracle[k])<=(k==3?2.e-6*oracle[k]:0.),
                        "Production pack -> GPU -> CPU oracle mismatch at step "+std::to_string(step)+
                        " record "+std::to_string(i)+" component "+std::to_string(k));
        }
        if (step==0) std::memcpy(anchor.data(),dst.data,sizeof anchor);
        if (step==offsets.size()-1)
            Require(std::memcmp(anchor.data(),dst.data,sizeof anchor)==0,"Repeated time was not bit-stable");
        const auto* untouched=dst.As<unsigned char>()+sizeof anchor;
        Require(std::all_of(untouched,untouched+sizeof(Slice),[](unsigned char x){return x==0xcc;}),
                "Live integration wrote past the two packed slots");
    }
    std::printf("Production pack -> shader -> FP64 Evaluate: %zu dispatches / %zu slices; "
        "Earth-scale origin and 1e12 s epoch, reverse/seek and bit-identical return to start.\n",
        offsets.size(),offsets.size()*prim.size());
}
}

int main() {
    try { Harness h; h.Init(); SpacetimeSliceTest::Run(h); }
    catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
