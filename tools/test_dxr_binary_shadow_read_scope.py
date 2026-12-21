"""Run the production DXR binary-shadow state transitions against a checked mock command list."""
from pathlib import Path
import os,shlex,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1]
src=(ROOT/'source/rendering/raytracing.cpp').read_text(encoding='utf-8-sig')
assets=(ROOT/'source/assets/texturemanager.cpp').read_text(encoding='utf-8-sig')
def seg(s,a,b):
    i=s.index(a)
    return s[i:s.index(b,i)]
production=seg(src,'    class GeometryReadBatch','    bool EnsureQuantizePipeline()')
classification=seg(src,'            if (shadowMaterial)\n            {\n                // Even unusual','            instances.push_back(instance);')
assert 'frame.BinaryShadowAlphaSlots.clear();' in src and 'frame.BinaryShadowNeedsMaterial = false;' in src
block=seg(src,'        // This trace records before g_Active is published.', '\n    }\n    if (NrdDenoiser::IsCompiled())')
assert block.index('PrepareBinaryShadowInputs(reads, frame);') < block.index('reads.Begin();') < block.index('trace();')
assert 'EndGlassRead' not in block and 'BeginGlassRead' not in block
assert 'binaryMaterialShadows = materialShadows && frame.BinaryShadowNeedsMaterial;' in src
assert 'binaryMaterialShadows ? static_cast<float>(frame.SceneGeometry.size())' in src
assert 'return texture.Resource;' in seg(assets,'TextureManager::GetTextureResource(', 'TextureManager::GetTextureResidentMip(')
assert '*allowComputeRead = texture.AllowComputeRead;' in assets
assert assets.count('texture.Resource = move(replacement);')==assets.count('texture.AllowComputeRead = false;')==2
assert 'data.AllowComputeRead = true;' in seg(assets,'int TextureManager::LoadIesProfile','uint64_t TextureManager::WriteIesProfileViews')
assert 'texture.AllowComputeRead = true;' in seg(assets,'auto& state = g_DynamicTextures[key];','// Publish completed BC caches')
bake=(ROOT/'source/rendering/materialgraphshader.cpp').read_text(encoding='utf-8-sig')
assert 'D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE' in seg(bake,'if (entry->Constants.Mode == static_cast<uint32_t>(Mode::DynamicOpacity))','bool created = false;')
CPP=r"""
#include "source/rendering/dxrshadowmask.h"
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <vector>
using namespace std;
using UINT=unsigned; using D3D12_RESOURCE_STATES=unsigned;
constexpr UINT D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE=1,D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=2,
    D3D12_RESOURCE_STATE_GENERIC_READ=3|4|8|16;
struct ID3D12Resource {UINT state=0,rest=0,changes=0;};
struct Ref {ID3D12Resource* p{};explicit operator bool()const{return p;}ID3D12Resource*Get()const{return p;}};
struct D3D12_RESOURCE_BARRIER {ID3D12Resource* res;UINT before,after;};
struct CD3DX12_RESOURCE_BARRIER {
    static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource*p,UINT a,UINT b){return {p,a,b};}
    static D3D12_RESOURCE_BARRIER UAV(ID3D12Resource*p){return {p,0,0};}
};
struct ID3D12GraphicsCommandList {
    UINT count=0;
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* barriers){
        for(UINT i=0;i<n;i++){
            auto b=barriers[i];assert(b.res && b.before==b.res->state && b.before!=b.after);
            b.res->state=b.after;b.res->changes++;count++;
        }
    }
};
struct BottomLevel {uint64_t Revision{};Ref Result;};uint64_t g_BlasRevision{};
struct RaytracingGeometry {
    struct {uint32_t StrideInBytes;} VertexView{};Ref Vertices,Indices,Texture,ShadowTexture;
    UINT VertexState{},IndexState{},ShadowMode=0;bool TextureAllowsComputeRead=false;
};
struct Instance {UINT InstanceID,InstanceMask;};
bool UsesClusteredGeometry(bool key){return key;}
struct FrameResources {
    vector<pair<UINT,bool>>BinaryShadowAlphaSlots,TransmissionShadowSlots;vector<RaytracingGeometry> SceneGeometry;
    bool BinaryShadowNeedsMaterial=false;
};
@PRODUCTION@
void classify(FrameResources& frame,const RaytracingGeometry& entry,Instance instance,bool key,bool shadowMaterial){
@CLASSIFY@
}
int main(){
 mt19937 rng(7925);uint64_t alpha=0,required=0,missingLegacy=0,transitions=0,opaqueFast=0;
 for(unsigned f=0;f<16384u;f++){
    FrameResources frame;ID3D12GraphicsCommandList cmd;
    array<ID3D12Resource,24> vb{},ib{},tex{};
    for(unsigned j=0;j<24;j++){
        // VB models UAV/scratch/vertex/upload, index models default/upload/compute.
        vb[j].state=vb[j].rest=array<UINT,4>{32u,4u,1u,D3D12_RESOURCE_STATE_GENERIC_READ}[j%4];
        ib[j].state=ib[j].rest=array<UINT,3>{8u,1u,D3D12_RESOURCE_STATE_GENERIC_READ}[j%3];
        tex[j].state=tex[j].rest=(j%3==0?3u:2u);
    }
    set<ID3D12Resource*> reads,expectedTransitions;const bool material=(f%9)!=0;
    bool anyNonOpaque=false;
    unsigned n=rng()%70;for(unsigned j=0;j<n;++j){
       bool neverAlpha=f%4==0;
       unsigned mode=neverAlpha?3u:rng()%4;bool special=material&&(mode==2||mode==3);
       // Normally material techniques exclude opaque bit; test rare force-non-opaque
       // materials sharing the bit as well. Opaque-only fast query is illegal then.
       unsigned mask=mode==3?4u:mode==1?3u:2u;
       if(f%29==0 && mode==3)mask|=1;
       if(special)mask |=DxrShadowMask::MaterialInstanceBits(mode);
       const bool cluster=rng()%5==0;
       auto& e=frame.SceneGeometry.emplace_back(); e.ShadowMode=mode;
       e.Vertices.p=&vb[rng()%24];e.VertexState=e.Vertices.p->rest;
       if(rng()%7!=0){e.Indices.p=&ib[rng()%24];e.IndexState=e.Indices.p->rest;}
       e.VertexView.StrideInBytes=array<UINT,5>{12,24,28,32,48}[rng()%5];
       if(rng()%3!=0){e.Texture.p=&tex[rng()%24];e.TextureAllowsComputeRead=e.Texture.p->rest==3;}
       if(rng()%5==0)e.ShadowTexture.p=&tex[3*(rng()%8)]; // dynamic opacity, already both readable
       classify(frame,e,{j,mask},cluster,special);
       if(special&&(mask&17u))anyNonOpaque=true;
       if(special&&mode==2){
           ++alpha;
           const bool sampled=e.ShadowTexture||e.Texture;
           if(sampled){ reads.insert(e.ShadowTexture?e.ShadowTexture.p:e.Texture.p);}
           if(sampled&&e.VertexView.StrideInBytes>=32){reads.insert(e.Vertices.p);if(e.Indices)reads.insert(e.Indices.p);}
           if(cluster&&e.Indices)reads.insert(e.Indices.p);
       }
    }
    assert(frame.BinaryShadowNeedsMaterial==anyNonOpaque);
    if(!frame.BinaryShadowNeedsMaterial)opaqueFast++;
    for(auto*p:reads)if(!(p->rest&1u))expectedTransitions.insert(p);
    // In previous code g_Active=false at dispatch; the late glass reader returned before transitions.
    missingLegacy+=expectedTransitions.size();required+=reads.size();
    {
        GeometryReadBatch scope(&cmd);PrepareBinaryShadowInputs(scope,frame);scope.Begin();
        auto verify=[&](auto& pool){for(auto& r:pool){
            assert(r.changes==unsigned(expectedTransitions.count(&r)));
            if(reads.count(&r))assert(r.state&1u);
            else assert(r.state==r.rest);
        }};verify(vb);verify(ib);verify(tex);
    }
    assert(cmd.count==2u*expectedTransitions.size());
    auto restored=[&](auto& pool){for(auto&r:pool)assert(r.state==r.rest);};
    restored(vb);restored(ib);restored(tex);transitions+=cmd.count;
 }
 printf("16384 frames; %llu alpha slots; %llu unique read requirements, %llu missing-state reads in old scope -> 0; "
        "%llu paired transition commands; %llu frames with no material candidate for binary rays.\n",
        (unsigned long long)alpha,(unsigned long long)required,(unsigned long long)missingLegacy,
        (unsigned long long)transitions,(unsigned long long)opaqueFast);
}
"""
with tempfile.TemporaryDirectory() as d:
 p=Path(d);cpp=p/'check.cpp';cpp.write_text(CPP.replace('@PRODUCTION@',production).replace('@CLASSIFY@',classification))
 subprocess.run([*shlex.split(os.environ.get("CXX","c++")),'-std=c++17','-O2',*shlex.split(os.environ.get('CXXFLAGS','')),'-I',ROOT,cpp,'-o',p/'test'],check=True)
 subprocess.run([p/'test'],check=True)
