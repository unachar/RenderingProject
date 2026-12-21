"""Record the actual FramePipeline shadow body with a D3D12 state/DSV recorder.
FRAME_SHADOW_REFERENCE can supply the previous FramePipeline.cpp for full A/B.
No Windows SDK or GPU required. Run: python3 tools/test_shadow_atlas_write_demand.py
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / 'source/rendering/framepipeline.cpp'
def body(src):
    return src.split('                "Shadow",', 1)[1].split(
        '[](ID3D12GraphicsCommandList* passCommandList) {', 1)[1].split(
            '\n                });', 1)[0]

STUB = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <vector>
using UINT = unsigned;
constexpr int D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=4, D3D12_RESOURCE_STATE_DEPTH_WRITE=16;
struct ID3D12Resource { int state=4; };
struct CD3DX12_RESOURCE_BARRIER {ID3D12Resource* p; int a,b;
 static CD3DX12_RESOURCE_BARRIER Transition(ID3D12Resource* p,int a,int b){return {p,a,b};}};
struct ID3D12GraphicsCommandList {
 unsigned barriers{};
 void ResourceBarrier(UINT n,const CD3DX12_RESOURCE_BARRIER* b){
    assert(n==1 && b->p && b->p->state==b->a && b->a!=b->b);
    b->p->state=b->b; ++barriers;
 }
};
struct {ID3D12Resource* p; ID3D12Resource* Get()const{return p;}} importedShadow;
struct RenderProfiler {struct ScopedEvent {ScopedEvent(const char*,ID3D12GraphicsCommandList*){}};};
bool validation, raster;
UINT count, cur, subset;
struct Flags {bool needed, cache, staticUpdate, stationaryOK, restoreOK, dynamicOK;};
Flags pages[32];
std::vector<unsigned> calls;
void Record(UINT event,UINT index=0){calls.push_back(event*32u+index);}
struct GPUDrivenValidation { static bool IsGpuValidationRun(){return validation;} };
struct Raytracing { static bool NeedsRasterShadowMaps(){return raster;} };
struct LightingResources {
 enum class ShadowCasterSubset{All,Moving,Stationary};
 static UINT GetShadowLightCount(){return count;}
 static bool ShouldRenderShadowPass(UINT i){Record(1,i);return pages[i].needed;}
 static bool UseStaticShadowCache(UINT i){Record(2,i);return pages[i].cache;}
 static bool ShouldRenderStaticShadowPass(UINT i){Record(3,i);return pages[i].staticUpdate;}
 static void SetShadowCasterSubset(ShadowCasterSubset s){subset=UINT(s);Record(4,subset);}
 static void SetCurrentShadowPassIndex(UINT i){cur=i;Record(5,i);}
 static void UpdateShadowConstantBuffer(){Record(6,cur);}
};
enum class RenderPass{ShadowMap};
struct ScenePasses {
 static bool BeginShadowPass(UINT i,bool preserve=false,UINT* stationary=nullptr){
    cur=i; Record(stationary?7u:(preserve?8u:9u),i);
    if(!importedShadow.Get())return false;
    if(stationary){ *stationary=i%4; return pages[i].stationaryOK; }
    assert(importedShadow.Get()->state==16); return pages[i].dynamicOK;
 }
 static void EndStaticShadowPass(UINT i){Record(10,i);}
 static bool RestoreStaticShadowDepth(UINT i){
    cur=i;Record(11,i);
    if(!importedShadow.Get())return false;
    assert(importedShadow.Get()->state==16); return pages[i].restoreOK;
 }
 static void EndShadowPass(){Record(12,cur);}
 static void EndShadowPassBatch(){Record(13);}
};
struct SystemManager {static void DrawSystem(RenderPass,bool){Record(14+subset,cur);}};
"""
TEST = r"""
int main(){
 std::mt19937 rng(4283);
 uint64_t oldCount=0,newCount=0,idle=0,updates=0,actions=0;
 ID3D12Resource atlas;
 for(UINT trial=0;trial<32768;++trial) {
    const UINT mode=trial%8;
    raster=mode!=1; validation=mode==2; count=mode==0?0:rng()%33;
    importedShadow.p=mode==7?nullptr:&atlas;
    bool eligible=false;
    for(UINT i=0;i<count;++i){
       auto b=[&]{return (rng()&1)!=0;};
       bool needed=mode==3?false:mode==4?i+1==count:b();
       pages[i]={needed,b(),b(),b(),b(),b()}; eligible|=needed;
    }
    ID3D12GraphicsCommandList oldList{},newList{};
    calls.clear();cur=subset=0;
    if(importedShadow.Get()){auto b=CD3DX12_RESOURCE_BARRIER::Transition(&atlas,4,16);oldList.ResourceBarrier(1,&b);}
    Old(&oldList);
    if(importedShadow.Get()){auto b=CD3DX12_RESOURCE_BARRIER::Transition(&atlas,16,4);oldList.ResourceBarrier(1,&b);}
    const auto expected=calls;const UINT oldCur=cur,oldSubset=subset;
    calls.clear();cur=subset=0;
    New(&newList);
    assert(calls==expected && cur==oldCur && subset==oldSubset);
    // The full array must be readable by the transparent shadow pass that follows.
    assert(atlas.state==4);
    const bool active=eligible && raster && !validation && importedShadow.Get();
    assert(newList.barriers==(active?2u:0u));
    assert(oldList.barriers==(importedShadow.Get()?2u:0u) && newList.barriers<=oldList.barriers);
    actions+=calls.size(); oldCount+=oldList.barriers;newCount+=newList.barriers;
    idle+=!active && importedShadow.Get(); updates+=active;
 }
 std::printf("32768 frames; %llu shadow actions identical. Idle/live frames with atlas %llu/%llu; "
             "full-atlas transitions %llu -> %llu; all exits PS_SRV.\n",
             (unsigned long long)actions,(unsigned long long)idle,(unsigned long long)updates,
             (unsigned long long)oldCount,(unsigned long long)newCount);
}
"""
def main():
    source = SRC.read_text(encoding='utf-8-sig')
    scope = source.split('    struct ShadowAtlasWriteScope',1)[1].split('\n}',1)[0]
    fresh = body(source)
    old_path = os.getenv('FRAME_SHADOW_REFERENCE')
    # The old pass is identical except that the graph unconditionally wrapped it in
    # barriers. A historical source file is optional for an independent comparison.
    old = body(Path(old_path).read_text(encoding='utf-8-sig')) if old_path else fresh.replace(
        'ShadowAtlasWriteScope atlasWrite{passCommandList, importedShadow.Get()};', '').replace('atlasWrite.Begin();','')
    assert 'atlasWrite' not in old
    with tempfile.TemporaryDirectory() as t:
        wd=Path(t)
        (wd/'test.cpp').write_text(STUB+'\nstruct ShadowAtlasWriteScope'+scope+
            '\nvoid Old(ID3D12GraphicsCommandList* passCommandList){'+old+'\n}\n'+
            '\nvoid New(ID3D12GraphicsCommandList* passCommandList){'+fresh+'\n}\n'+TEST)
        cmd=(['cl','/nologo','/EHsc','/std:c++17','/O2','test.cpp','/Fe:test.exe'] if os.name=='nt' else
             [os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','test.cpp','-o','test.exe'])
        subprocess.run(cmd,cwd=wd,check=True)
        subprocess.run([wd/'test.exe'],check=True)
if __name__=='__main__':
    main()
