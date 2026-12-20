"""Exercise the VSM page cache code used by RebuildLightCache across raster, DXR and conventional frames.

Compiles the two production frame/page blocks against a small independent state-machine oracle.
Not a GPU test. Run: python tools/test_shadow_page_cache_modes.py
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / "source/rendering/lightingresources.cpp").read_text(encoding="utf-8-sig")
def block(start, end):
    first = source.index(start)
    return source[first:source.index(end, first)]

frame = block("        uint64_t virtualSceneKey =", "        if (!skipCasterKeys)")
page = source.split("const XMMATRIX pageViewProjection = XMMatrixTranspose(fullViewProjection * crop);", 1)[1]
page = page[:page.index("\n                }\n            }\n        }")]
page = page.replace("uint64_t pageProjectionKey =", "++projectionHashes; uint64_t pageProjectionKey =")
frame = frame.replace("memset(g_VirtualShadowPageCache", "++clears; memset(g_VirtualShadowPageCache")

fixture = r"""
#include "rendering/shadowpageregions.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <vector>
using namespace std;
using UINT = unsigned;
struct XMFLOAT3 {float x,y,z;};
using XMMATRIX = array<uint32_t,16>;
struct Page {
    int GlobalPageX{},GlobalPageY{}; uint64_t ProjectionKey{},ContentKey{},StaticContentKey{};
    bool StaticValid{},Valid{};
};
struct ShadowRenderPass {
    XMMATRIX ViewProjection{}; unsigned Params{},Layer{},X{},Y{},Width{},Height{};
    int LogicalPageX{},LogicalPageY{}; unsigned VirtualLevel{};
    bool ClearLayer{},VirtualPage{},NeedsRender{},StaticNeedsRender{};
    bool operator==(const ShadowRenderPass&) const = default;
};
Page g_VirtualShadowPageCache[4][16][16]{}, reference[4][16][16]{};
array<ShadowRenderPass,64> g_ShadowRenderPasses; unsigned g_ShadowRenderPassCount;
struct {bool HasLight; XMFLOAT3 Component;} g_CachedDirectionalLight;
XMFLOAT3 ShadowCastDirection(XMFLOAT3 p){return p;}
unsigned g_ShadowMapParams[]={8,7,6,5}; float g_DirectionalShadowMode;
unsigned g_FrameSerial{}, projectionHashes{},clears{},pages{}, transitions{}, rasterPages{};
bool rt{},cache{},g_StaticShadowCacheAvailable{},g_VirtualShadowCacheHit{},referenceDraw{};
namespace RendererState {constexpr unsigned g_kVIRTUAL_SHADOW_PAGE_SIZE=128;}
namespace Raytracing {bool UsesRaytracedShadows(){return rt;}}
namespace RendererSettings {bool GetCacheVirtualShadowPages(){return cache;}}
namespace ShadowPages {struct CasterFrustum {explicit CasterFrustum(const XMMATRIX&){} bool Intersects(XMFLOAT3 p,float)const{return p.x>=0;}};}
uint64_t hashBytes(uint64_t h,const void* p,size_t n) {
    for (auto* b=static_cast<const uint8_t*>(p); n--; ) h=(h^*b++)*1099511628211ull;
    return h;
}
template<class T> uint64_t add(uint64_t h,const T& x){return hashBytes(h,&x,sizeof(x));}
void check(bool b){if(!b){fprintf(stderr,"frame %u failed\n",g_FrameSerial); abort();}}
void step(int start,int salt,int casterSeed,unsigned levels){
    constexpr uint64_t basis=1469598103934665603ull;
    const bool virtualMode=g_DirectionalShadowMode==1.f;
    const bool retains=virtualMode&&!rt;
    static bool prev=false; transitions+=prev&&!retains; prev=retains;
    if (!retains) for(auto& level:reference)for(auto& row:level)for(auto& p:row)p={};
    const uint64_t base=g_CachedDirectionalLight.HasLight?add(basis,g_CachedDirectionalLight.Component):basis;
    bool hit=virtualMode;
    g_ShadowRenderPassCount=0;
    @FRAME@
    if (!skipCasterKeys){
        for(unsigned i=0;i<4;++i)
            casterKeys.push_back({{float(int(i)-1),0,0},1,uint64_t(casterSeed)*4+i,(i%2)==0});
    }
    vector<ShadowRenderPass> expect;
    for(UINT layer=0; virtualMode && layer<levels; ++layer)for(unsigned idx=0;idx<16;++idx){
        const int globalPageX=start+int(idx%4),globalPageY=-start+int(idx/4);
        const UINT virtualLevel=layer,physicalPageX=unsigned(globalPageX)&15,physicalPageY=unsigned(globalPageY)&15;
        const UINT pageGrid=16;
        XMMATRIX pageViewProjection{};
        for(unsigned k=0;k<16;k++)pageViewProjection[k]=(unsigned(globalPageX)*73+unsigned(globalPageY)*31+layer*5+k+salt);
        const auto proj=add(basis,pageViewProjection);
        auto content=add(add(add(add(base,virtualLevel),globalPageX),globalPageY),pageViewProjection);
        auto stat=base;
        if (retains && cache) for(unsigned i=1;i<4;++i){
            uint64_t key=uint64_t(casterSeed)*4+i; content=add(content,key); if(i%2)stat=add(stat,key);
        }
        auto& old=reference[layer][physicalPageY][physicalPageX];
        const bool mapped=old.Valid && old.GlobalPageX==globalPageX && old.GlobalPageY==globalPageY && proj==old.ProjectionKey;
        const auto period=1u<<layer;
        const bool due=referenceDraw?(g_FrameSerial+physicalPageX+physicalPageY*16)%period==0:g_FrameSerial%period==period/2;
        const bool draw=!cache||!mapped||(old.ContentKey!=content && due);
        const bool drawStatic=!cache||!mapped||!old.StaticValid||old.StaticContentKey!=stat;
        expect.push_back({pageViewProjection,g_ShadowMapParams[layer],layer,physicalPageX*128,physicalPageY*128,
                          128,128,globalPageX,globalPageY,layer,false,true,draw,drawStatic});
        if(draw){hit=false;old={globalPageX,globalPageY,proj,content,stat,g_StaticShadowCacheAvailable,!rt};}
        ++pages; rasterPages+=retains;
        @PAGE@
    }
    check(g_ShadowRenderPassCount==expect.size() && g_VirtualShadowCacheHit==hit);
    for(unsigned i=0;i<expect.size();i++)check(g_ShadowRenderPasses[i]==expect[i]);
    for(unsigned l=0;l<4;l++)for(unsigned y=0;y<16;y++)for(unsigned x=0;x<16;x++){
        auto& a=g_VirtualShadowPageCache[l][y][x];auto& b=reference[l][y][x];
        check(a.Valid==b.Valid);
        if(a.Valid)check(a.GlobalPageX==b.GlobalPageX && a.GlobalPageY==b.GlobalPageY && a.ProjectionKey==b.ProjectionKey &&
                          a.ContentKey==b.ContentKey && a.StaticContentKey==b.StaticContentKey && a.StaticValid==b.StaticValid);
    }
}
int main(){
    mt19937 rng(450617);
    int salt=0, caster=0, window=0;
    for(unsigned f=0;f<4096;f++){
        ++g_FrameSerial;
        if(f<96){rt=f<64; g_DirectionalShadowMode=f>=32?1.f:0.f;cache=true;g_StaticShadowCacheAvailable=true;}
        else if(f%7==0){g_DirectionalShadowMode=float(rng()%3);rt=rng()%2;cache=rng()%2;}
        if(f%17==0)g_CachedDirectionalLight={bool(rng()%2),{float(rng()%5),-1,0}};
        if(f%5==0)referenceDraw=rng()%2;
        if(f%31==0)++caster;
        if(f%53==0)++salt;
        if(f%19==0)window=int(rng()%129)-64;
        if(f%41==0){g_StaticShadowCacheAvailable=!g_StaticShadowCacheAvailable;
            for(auto& level:reference)for(auto& row:level)for(auto& p:row)p.StaticValid=false;
            for(auto& level:g_VirtualShadowPageCache)for(auto& row:level)for(auto& p:row)p.StaticValid=false;}
        if(f%157==0){for(auto& level:reference)for(auto& row:level)for(auto& p:row)p.Valid=p.StaticValid=false;
            for(auto& level:g_VirtualShadowPageCache)for(auto& row:level)for(auto& p:row)p.Valid=p.StaticValid=false;}
        step(window,salt,caster,f<96?4u:(f%11u==0?0u:4u));
    }
    printf("4096 frames, %u pages; projection hashes %u (raster pages %u); full clears %u (mode exits %u); %zu B/clear\n",
           pages,projectionHashes,rasterPages,clears,transitions,sizeof(g_VirtualShadowPageCache));
    return projectionHashes!=rasterPages || clears!=transitions;
}
"""
with tempfile.TemporaryDirectory() as td:
    folder = Path(td)
    cpp = folder / "page.cpp"
    cpp.write_text(fixture.replace("@FRAME@", frame).replace("@PAGE@", page), encoding="utf-8")
    exe = folder / "page"
    subprocess.run([*shlex.split(os.environ.get("CXX","c++")),"-std=c++20","-O2","-I",str(ROOT/"source"),
                    str(cpp),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
