"""Compare TLAS material candidate routing and shader-mode acceptance to legacy masks.
Counts candidate shader invocations in a deterministic traversal oracle, not RTX timings.
"""
from pathlib import Path
import os
import shlex
import tempfile
import subprocess

ROOT = Path(__file__).resolve().parents[1]
src = (ROOT / "source/rendering/raytracing.cpp").read_text(encoding="utf-8-sig")
shadow = (ROOT / "shader/hlsl/RayShadowMaterial.hlsli").read_text(encoding="utf-8-sig")
trace = (ROOT / "shader/hlsl/RaytracingCS.hlsl").read_text(encoding="utf-8-sig")
def segment(s,a,b):
    pos = s.index(a)
    return s[pos:s.index(b,pos)]
build = segment(src,'            const bool shadowMaterial = materialShadowCaster(entry);','            instance.AccelerationStructure')
caster = segment(src,'        const auto materialShadowCaster =','        const auto geometryKey =')
select = segment(shadow,'    const uint mask = modes ==','    return RayShadowTraceMaterial(ray, mask')
assert 'DxrShadowMask::Opaque | DxrShadowMask::AlphaTest, RAY_SHADOW_EVALUATE_ALPHA_TEST,' in trace
assert 'DxrShadowMask::Transmittance' in select and 'DxrShadowMask::Opaque | DxrShadowMask::Material' in select
assert 'static_cast<float>((g.ShadowMode & 3u) + (g.TwoSidedShadow ? 4u : 0u))' in src
assert 'instance.InstanceID = static_cast<UINT>(instances.size());' in src
assert 'const auto& g = frame.SceneGeometry[i];' in src
CPP = r"""
#include "source/rendering/dxrshadowmask.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>
using uint=unsigned;
enum {D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE=1,D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE=2};
struct RaytracingGeometry { unsigned ShadowMode; float Transmission; bool CastShadow; };
struct Instance {unsigned InstanceMask=0,Flags=0;};
struct Frame {bool HasTransmittanceShadowCasters=false;};
Instance produce(RaytracingGeometry entry, bool materialShadows) {
    Instance instance;Frame frame;
@CASTER@
@BUILD@
    return instance;
}
unsigned lightingMask(unsigned modes) {
    constexpr unsigned RAY_SHADOW_EVALUATE_TRANSMITTANCE=2;
@SELECT@
    return mask;
}
struct Hit {Instance oldInst, newInst;unsigned mode;bool cutout,face;float t;std::array<float,3> tr;};
using RGB=std::array<float,3>;
struct Result {RGB tr{1,1,1};float t=65504;unsigned visits=0;};
std::array<std::uint64_t,3> oldCounts{}, newCounts{};
Result trace(const std::vector<Hit>& hits,unsigned which,bool closest,bool old) {
    const unsigned modes=which==0?1u:which==1?2u:3u;
    const unsigned mask=old?(which==1?8:9):(which==0?DxrShadowMask::Opaque|DxrShadowMask::AlphaTest:lightingMask(modes));
    Result res;
    for(auto& h:hits){
        const auto d=old?h.oldInst:h.newInst;
        if(!(mask & d.InstanceMask) || h.t>res.t)continue;
        bool block=true;
        if(d.Flags & D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE){
            ++res.visits;block=false;
            if(h.mode==2 && (modes&1))block=h.cutout;
            if(h.mode==3 && (modes&2) && h.face)for(unsigned k=0;k<3;k++)res.tr[k]*=h.tr[k];
            if(!block && !closest && *std::max_element(res.tr.begin(),res.tr.end())<1.0f/1024.0f){res.tr={0,0,0};break;}
        }
        if(block){res.t=h.t;if(!closest)break;}
    }
    if(res.t!=65504)res.tr={0,0,0};
    return res;
}
int main(){
    // All eight hardware bits fit, prior glass/opaque/AO/aggregate/generic visibility is unchanged.
    for(unsigned mode=0;mode<4;mode++)for(unsigned trans=0;trans<2;trans++)
    for(unsigned cast=0;cast<2;cast++)for(unsigned en=0;en<2;en++){
        RaytracingGeometry e{mode,float(trans),bool(cast)}; auto d=produce(e,en);
        const unsigned bits=trans?4u:cast?3u:2u;const bool special=en&&(mode==2||mode==3);
        const unsigned previous=bits|(special?8u:0u);
        for(unsigned mask:{0u,1u,2u,3u,4u,6u,7u,8u,9u,15u,64u,128u,255u})
            assert(bool(mask & previous)==bool(mask & d.InstanceMask));
        assert((d.Flags&2u)==(special?2u:0u));
        assert(bool(d.InstanceMask&16u)==(special&&mode==2));
        assert(bool(d.InstanceMask&32u)==(special&&mode==3));
        assert(d.InstanceMask<=255u);
    }
    std::mt19937 rng(8194);std::vector<Hit> hits;unsigned comparisons=0;
    for(unsigned ray=0;ray<32768;++ray){
        hits.clear();unsigned n=1+rng()%22; const bool materialOn=(ray%7)!=0;
        for(unsigned j=0;j<n;++j){
            unsigned mode=(ray%19==0)?2u:(ray%19==1)?3u:rng()%4u;
            bool cast=mode==1 || (ray%17==0);float optical=(ray%11==0||mode==3)?1.f:0.f;
            const auto d=produce({mode,optical,cast},materialOn);auto old=d;old.InstanceMask&=15;
            hits.push_back({old,d,mode,rng()%4u!=0,rng()%3u!=0,float(1u+rng()%20000),
                {float(rng()%5)*.25f,float(rng()%9)*.125f,float(rng()%17)*.0625f}});
        }
        // Unsorted candidate order; same-order comparison checks nearest distance, binary visibility,
        // colored multi-pane products and early abort. Unordered first hits are not prescribed by DXR.
        for(unsigned which=0;which<3;which++)for(bool closest:{false,true}){
            auto a=trace(hits,which,closest,true),b=trace(hits,which,closest,false);
            assert(a.tr==b.tr && a.t==b.t && b.visits<=a.visits);++comparisons;
            oldCounts[which]+=a.visits;newCounts[which]+=b.visits;
        }
    }
    for(unsigned i=0;i<3;++i)printf("%s shader candidates: %llu -> %llu\n",
        i==0?"binary sun":i==1?"sun transmission":"mixed shadows",
        (unsigned long long)oldCounts[i],(unsigned long long)newCounts[i]);
    assert(newCounts[0]<oldCounts[0] && newCounts[1]<oldCounts[1] && newCounts[2]==oldCounts[2]);
    printf("%u path comparisons; colored visibility, closest/ordered hit distance matched.\n",comparisons);
}
"""
with tempfile.TemporaryDirectory() as d:
    folder=Path(d); p=folder/'mask.cpp'; p.write_text(CPP.replace('@CASTER@',caster).replace('@BUILD@',build).replace('@SELECT@',select))
    subprocess.run([*shlex.split(os.environ.get('CXX','c++')),'-std=c++17','-O2',*shlex.split(os.environ.get('CXXFLAGS','')),'-I',ROOT,p,'-o',folder/'mask'],check=True)
    subprocess.run([folder/'mask'],check=True)
