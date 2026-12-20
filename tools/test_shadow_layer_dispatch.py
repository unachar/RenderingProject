"""Compare the actual atlas-merge dispatcher in RebuildLightCache to the old per-light scan.

CPU-only: matrix arithmetic and pass metadata are compared; this does not render depth.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
source = (ROOT / 'source/rendering/lightingresources.cpp').read_text(encoding='utf-8-sig')
begin = source.index('        // 隣接する更新対象ページを')
code = source[begin:source.index('        g_LightCacheValid = true;', begin)]
probe = 'const auto& pass = g_ShadowRenderPasses[i];'
assert code.count(probe) == 1
code = code.replace(probe, '++visits; ' + probe)

fixture = r'''
#include "rendering/shadowpageregions.h"
#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <vector>
using namespace std;
using UINT = unsigned;
namespace RendererState { constexpr UINT g_kVIRTUAL_SHADOW_PAGE_SIZE=128; }
using XMMATRIX = array<array<float,4>,4>;
XMMATRIX XMMatrixTranspose(XMMATRIX a){for(int i=0;i<4;++i)for(int j=0;j<i;++j)swap(a[i][j],a[j][i]);return a;}
XMMATRIX operator*(const XMMATRIX& a,const XMMATRIX& b){XMMATRIX r{};for(int i=0;i<4;++i)for(int j=0;j<4;++j)
    for(int k=0;k<4;++k)r[i][j]+=a[i][k]*b[k][j];return r;}
XMMATRIX XMMatrixScaling(float x,float y,float z){XMMATRIX a{};a[0][0]=x;a[1][1]=y;a[2][2]=z;a[3][3]=1;return a;}
XMMATRIX XMMatrixTranslation(float x,float y,float z){auto a=XMMatrixScaling(1,1,1);a[3][0]=x;a[3][1]=y;a[3][2]=z;return a;}
struct Pass {XMMATRIX ViewProjection{}; UINT Layer,X,Y,Width,Height;int LogicalPageX,LogicalPageY;
    bool VirtualPage,NeedsRender,StaticNeedsRender; bool operator==(const Pass&) const=default;};
unsigned long long visits,oldVisits;
void actual(vector<Pass>& g_ShadowRenderPasses,UINT g_ShadowLightCount,float g_DirectionalShadowMode,
            bool referenceDraw,bool g_VirtualShadowCacheHit){
    const auto g_ShadowRenderPassCount=g_ShadowRenderPasses.size();
    @PRODUCTION@
}
void expected(vector<Pass>& passes, UINT layers,bool ref){
    constexpr auto size=RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
    for(UINT l=0;!ref&&l<layers;++l){
        vector<ShadowPages::Tile> tiles;
        for(UINT p=0;p<passes.size();++p){ ++oldVisits; const auto& s=passes[p];
            if(s.Layer==l && s.VirtualPage && s.NeedsRender)tiles.push_back({s.X/size,s.Y/size,s.LogicalPageX,s.LogicalPageY,p}); }
        for(auto region:ShadowPages::Merge(tiles)){
            auto& first=passes[region.First.Pass];
            const auto expand=XMMatrixTranslation(-float(region.Width-1),float(region.Height-1),0)*
                              XMMatrixScaling(1.f/region.Width,1.f/region.Height,1);
            first.ViewProjection=XMMatrixTranspose(XMMatrixTranspose(first.ViewProjection)*expand);
            first.Width=size*region.Width;first.Height=size*region.Height;
            for(const auto& t:tiles){if(t.Pass!=region.First.Pass && t.X>=region.First.X && t.Y>=region.First.Y &&
                t.X<region.First.X+region.Width && t.Y<region.First.Y+region.Height){
                first.StaticNeedsRender|=passes[t.Pass].StaticNeedsRender;passes[t.Pass].NeedsRender=false;}}
        }
    }
}
int main(){
    mt19937 rng(22251); constexpr auto size=RendererState::g_kVIRTUAL_SHADOW_PAGE_SIZE;
    for(unsigned f=0;f<8192;++f){
        unsigned layers=f<4?8:rng()%9;bool virtualMode=f<4?f!=2:(rng()%3!=0);
        unsigned firstLayer=f<4?0:rng()%(layers+1), levels=virtualMode?(f<4?4:min(4u,layers-firstLayer)):0;
        bool ref=f<4?f==3:f%7==0; bool hit=virtualMode;
        vector<Pass> passes;
        for(unsigned l=0;l<layers;++l){
            const bool v=l>=firstLayer&&l<firstLayer+levels; const int cx=int(rng()%81)-40,cy=int(rng()%81)-40;
            unsigned count=v?16:1;
            if(f>=4 && l==layers-1 && f%11==0)count=rng()%(count+1);
            for(unsigned t=0;t<count;++t){int x=cx+int(t%4),y=cy+int(t/4);
                const bool dirty=!v || (f==0?true:f==1?false:f%5==0?false:f%5==1?true:(rng()&1)!=0);
                Pass p{{},l,(unsigned(x)&15)*size,(unsigned(y)&15)*size,v?size:2048,v?size:2048,x,y,v,dirty,bool(rng()&1)};
                for(auto& row:p.ViewProjection)for(auto& e:row)e=float(int(rng()%200)-100)*.125f;
                passes.push_back(p);if(v&&dirty)hit=false;
            }
        }
        auto oracle=passes;
        auto before=visits,oldBefore=oldVisits;
        expected(oracle,layers,ref);actual(passes,layers,virtualMode?1.f:2.f,ref,hit);
        if(passes!=oracle){fprintf(stderr,"frame %u: changed pass order, projection, extent or flags\n",f);return 1;}
        auto n=visits-before,old=oldVisits-oldBefore;
        if(f<4)printf("case %u: %llu -> %llu page-classification visits\n",f,old,n);
        if(n!=(virtualMode&&!ref&&!hit?passes.size():0)){fprintf(stderr,"frame %u: redundant pass scan\n",f);return 2;}
    }
    printf("8192 frames: %llu -> %llu page-classification visits; projections/extents/flags identical\n",oldVisits,visits);
}
'''
with tempfile.TemporaryDirectory() as tmp:
    path = Path(tmp)
    cpp = path/'fixture.cpp'
    cpp.write_text(fixture.replace('@PRODUCTION@', code),encoding='utf-8')
    exe=path/'fixture'
    subprocess.run([*shlex.split(os.environ.get('CXX','c++')), '-std=c++20','-O2','-I',str(ROOT/'source'),str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
