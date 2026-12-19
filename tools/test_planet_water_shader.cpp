/*
Standalone software Vulkan differential test, no scene or engine launch. Receiver
and airward ray data are supplied independently of the camera's opaque depth.
Finite normal binary32 is the supported range of uploaded nonzero values.

set -eu
root=$PWD
compiler=${DXC:-$(command -v dxc)}
headers=${VULKAN_INCLUDE:-/usr/include}
scratch=$(mktemp -d)
trap 'rm -r -- "$scratch"' EXIT
cd "$scratch"
export XDG_CACHE_HOME="$scratch/cache"
sed -n '/^using F4 =/q; p' "$root/tools/test_unified_field_software_vulkan.cpp" > water_harness.inc
"${CXX:-c++}" -std=c++20 -Wall -Wextra -Werror -pedantic -O2 -I "$headers" -I "$root/source" -I "$scratch" "$root/tools/test_planet_water_shader.cpp" -l:libvulkan.so.1 -o test
src="$root/shader/hlsl/PlanetWaterCompositeCS.hlsl"
args=(-T cs_6_0 -E DispatchPlanetWaterComposite -WX -Ges -Gis -O3)
"$compiler" "${args[@]}" "$src" -Fo water.dxil
"$compiler" "${args[@]}" -spirv -fspv-target-env=vulkan1.2 -fvk-use-dx-layout -fvk-t-shift 1 0 -fvk-u-shift 4 0 "$src" -Fo water.spv
./test
*/

#include "water_harness.inc"
#include "rendering/field/planetwatercompose.h"
#include <cfloat>

namespace WaterTest
{
namespace F=UnifiedField;
namespace W=F::PlanetWaterOptics;
namespace C=F::PlanetWaterCompose;
using Four=std::array<float,4>;
using FourU=std::array<uint32_t,4>;
struct Query { Four depth; FourU meta; Four incident,normal,rDir,rRgb,tDir,tRgb,sigma,scatter,trans; };
struct Output {Four surf,scene;};
static_assert(sizeof(Query)==176 && sizeof(Output)==32);
Four Pack(F::Vec3 v,float w=0){return {float(v.x),float(v.y),float(v.z),w};}
F::Vec3 Vec(Four v){return {v[0],v[1],v[2]};}
Query Base(float cosine, bool air, unsigned k=0)
{
    const double s=std::sqrt(1.0-double(cosine)*cosine);
    const F::Vec3 n=k%2 ? F::Vec3{.6,.8,0} : F::Vec3{0,1,0};
    const F::Vec3 h=k%2 ? F::Vec3{.8,-.6,0} : F::Vec3{1,0,0};
    const double a=air?-cosine:cosine;
    Query q{};
    q.depth={.04f,.07f,.09f,0}; q.meta={air?0u:1u,1,air?1u:2u,0};
    q.incident=Pack({a*n.x+s*h.x,a*n.y+s*h.y,0},1.f); q.normal=Pack(n,1.333f);
    q.rRgb={2,4,10,0}; q.tRgb={17,11,5,0}; q.sigma={.2f,.1f,.001f,4};
    q.scatter={.75f,.6f,.25f,0}; q.trans={.02f,.22f,1,0};
    return q;
}
W::InterfaceQuery Iface(const Query& q)
{
    return {Vec(q.incident),Vec(q.normal),q.meta[0]==0?W::Side::Air:W::Side::Water,
            {q.incident[3],q.normal[3]}};
}
void SetRays(Query& q)
{
    W::InterfaceResult b;
    if(W::EvaluateInterface(Iface(q),b)==W::Status::Ok) {q.rDir=Pack(b.reflected); q.tDir=Pack(b.refracted);}
}
struct Case{Query q; C::Status status; C::Result result;};
std::vector<Case> Cases()
{
    std::vector<Case> out;
    auto add=[&](Query q){
        SetRays(q);
        W::InterfaceResult b{};
        (void)W::EvaluateInterface(Iface(q),b);
        C::Query cq;
        cq.depth={q.depth[0],q.depth[1],q.depth[2]}; cq.boundary=Iface(q); cq.camera={Vec(q.scatter),Vec(q.trans)};
        if(q.meta[1]) cq.reflected=C::ReflectedRay{b.reflected,{Vec(q.rRgb)}};
        if(q.meta[2]==1) cq.transmitted=C::SubmergedRay{b.refracted,{Vec(q.tRgb)},{q.sigma[3],Vec(q.sigma)}};
        if(q.meta[2]==2) cq.transmitted=C::ExteriorRay{b.refracted,{Vec(q.tRgb)}};
        C::Result result; auto status=C::Compose(cq,result);
        out.push_back({q,status,result});
    };
    for(unsigned k=0;k<1024;++k)
    {
        const bool air=(k%4)<2;
        const float u=(k/4+.33f)/256.f;
        auto q=Base(u,air,k);
        q.normal[3]=1.1f+u*.6f;
        q.sigma[3]=u*30.f;
        q.rRgb[1]=u; q.tRgb[2]=u*40.f; q.scatter[2]=u*.3f; q.trans[0]=u;
        add(q);
    }
    auto q=Base(1,true);
    q.depth[0]=0; add(q);
    q.depth[0]=q.depth[1]; add(q); q.depth[0]=q.depth[2]; add(q);
    q.depth[0]=.5; add(q); q.depth[0]=-1; add(q); q.depth[0]=NAN; add(q);
    q=Base(1,true); q.meta[1]=0; add(q); q.meta[1]=1; q.meta[2]=0; add(q); q.meta[2]=2; add(q);
    q=Base(.8f,false); q.meta[2]=1; add(q);
    q=Base(1,true); q.normal[3]=q.incident[3]; q.meta[1]=0; add(q);
    q=Base(0,true); q.meta[2]=0; add(q);
    q=Base(.3f,false); q.meta[2]=0; add(q);
    q=Base(1,true); q.scatter[0]=NAN; add(q);
    q=Base(1,true); q.normal[1]=-1; add(q);
    q=Base(1,true); q.sigma[1]=-.1f; add(q); q.sigma[1]=.1f; q.sigma[3]=-1; add(q);
    q=Base(1,true); q.rRgb={0,0,0,0}; q.tRgb={1e35f,1e28f,1e36f,0};
    q.sigma={1,1,1,110}; q.trans={1,1,1,0}; q.scatter={0,0,0,0}; add(q);
    q=Base(1,true); q.sigma={0,1,FLT_MAX,FLT_MAX}; add(q); // bounded total product, vacuum preserved
    q=Base(.6f,true); add(q); out.back().q.tDir=out.back().q.incident; out.back().status=C::Status::MismatchedRay;
    add(q); out.back().q.rDir={0,0,0,0}; out.back().status=C::Status::MismatchedRay;
    q=Base(1,true); add(q); out.back().q.depth[1]=std::numeric_limits<float>::denorm_min(); out.back().status=C::Status::InvalidInput;
    q=Base(1,true); add(q); out.back().q.meta[3]=8; out.back().status=C::Status::InvalidInput;
    // No-energy branches need no samples or optical parameters. Invalid front
    // media deliberately cannot mask earlier reverse-depth ownership results.
    q=Base(0,true); q.normal[3]=1; q.meta[1]=0; q.rRgb={NAN,NAN,NAN,0}; add(q);
    q=Base(.3f,false); q.meta[2]=0; q.tRgb={NAN,NAN,NAN,0}; q.sigma={NAN,NAN,NAN,NAN}; add(q);
    q=Base(1,false); q.sigma={NAN,NAN,NAN,NAN}; add(q);
    q=Base(1,true); q.depth[0]=q.depth[2]; q.trans[0]=NAN; q.tRgb[0]=NAN; q.meta[1]=0; add(q);
    q.depth[0]=q.depth[1]; add(q);
    q=Base(1,true); q.trans={0,0,0,0}; add(q);
    q=Base(1,true); q.scatter={1,2,3,0}; q.trans={1,1,1,0}; q.sigma[3]=0; add(q);
    // The float critical guard deliberately refuses uncertain pixels instead of
    // borrowing a double-precision classification for a rounded source ray.
    q=Base(float(std::sqrt(1.0-1.0/(1.333f*double(1.333f)))),false);
    add(q); out.back().status=C::Status::InterfaceIndeterminate;
    // Above float maximum, but finite and representable in the CPU double reference.
    q=Base(1,false); q.tRgb={FLT_MAX,0,0,0}; add(q); out.back().status=C::Status::NonRepresentable;
    return out;
}
void Run()
{
    auto cases=Cases(); Harness h; h.Init(); Buffer queries,output,status;
    const size_t n=cases.size();
    h.Alloc(queries,(n+3)*sizeof(Query)); h.Alloc(output,(n+3)*sizeof(Output)); h.Alloc(status,(n+3)*sizeof(uint32_t));
    auto p=h.Compile("water.spv","DispatchPlanetWaterComposite");
    for(size_t i=0;i<n;++i) queries.As<Query>()[i]=cases[i].q;
    auto run=[&](size_t ni,size_t no,size_t ns) {
        h.Bind(1,queries,ni*sizeof(Query)); h.Bind(4,output,no*sizeof(Output)); h.Bind(5,status,ns*sizeof(uint32_t));
        Harness::Fill(output,0xcd); Harness::Fill(status,0xab);
        h.Dispatch({{p,uint32_t((n+63)/64+2)}});
        size_t ok=0;
        for(size_t i=0;i<n+3;++i) {
            bool enabled=i<std::min({ni,no,ns});
            if(enabled) {
                const auto s=status.As<uint32_t>()[i];
                Require(s==uint32_t(cases[i].status),"water status query "+std::to_string(i)+" got "+std::to_string(s)+" expected "+std::to_string(uint32_t(cases[i].status)));
            } else Require(status.As<uint32_t>()[i]==0xabababab,"status tail changed");
            if(enabled && cases[i].status==C::Status::Composed) {
                ++ok;
                const auto& got=output.As<Output>()[i];const auto& expected=cases[i].result;
                for(unsigned ch=0;ch<3;++ch)
                    for(auto [v,e]:{std::pair{got.surf[ch],Pack(expected.surfaceRadiance)[ch]},std::pair{got.scene[ch],Pack(expected.sceneRadiance)[ch]}}) {
                        const double tol=std::max(2e-27,1.5e-4*std::abs(double(e)));
                        Require(std::isfinite(v)&&std::abs(double(v)-e)<=tol,"water color query "+std::to_string(i)+" ch "+std::to_string(ch)+" got "+std::to_string(v)+" expected "+std::to_string(e));
                    }
                Require(got.surf[3]==1 && got.scene[3]==1,"color tags");
            } else {
                auto* bytes=reinterpret_cast<const unsigned char*>(output.As<Output>()+i);
                Require(std::all_of(bytes,bytes+sizeof(Output),[](unsigned char a){return a==0xcd;}),"rejected pixel modified");
            }
        }
        std::printf("Water composition %zu in range; %zu valid; intact rejected colors/tails.\n",std::min({ni,no,ns}),ok);
    };
    run(n,n,n); run(n-1,n,n); run(n,n-2,n); run(n,n,n-3);
}
}
int main() {
    try {WaterTest::Run();return 0;}
    catch(const std::exception& e){std::fprintf(stderr,"%s\n",e.what());return 1;}
}
