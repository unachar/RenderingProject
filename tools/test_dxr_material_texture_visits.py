"""Differentially exercise the production DXR graph table with a portable resource API."""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
src = (root/'source/rendering/rayreflections.cpp').read_text(encoding='utf-8-sig')
func = src[src.index('    template <typename TrackSampled>\n    void WriteMaterialTextureTable'):src.index('    void BufferSrv(', src.index('    void WriteMaterialTextureTable'))]
# Count attempts to resolve a table entry, not just actual descriptor writes.
needle = 'const int srvIndex ='
assert func.count(needle) == 1
func = func.replace(needle, '++visits; ' + needle)
preamble = r"""
#include <algorithm>
#include <cstring>
#include <array>
#include <bit>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <tuple>
#include <vector>
using UINT=unsigned;
using std::vector;
constexpr UINT kMaterialTextureCount=512,kMaterialTextureDescriptors=900;
constexpr UINT kMaterialSlotGroupWidth=sizeof(uint32_t);
constexpr UINT kMaterialSlotGroupCount=(kMaterialTextureCount+3)/4;
using MaterialSlotWords=std::array<uint32_t,kMaterialSlotGroupCount>;
namespace RendererState { constexpr int g_kTEXTURE_SRV_START_INDEX=177; }
constexpr int base=RendererState::g_kTEXTURE_SRV_START_INDEX;
constexpr int D3D12_RESOURCE_DIMENSION_TEXTURE2D=3, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=9;
struct ID3D12Resource {
    struct Desc { int Dimension=3, DepthOrArraySize=1; } desc;
    Desc GetDesc() const {return desc;}
};
template<class T> struct ComPtr {
    T* p=nullptr;
    T* Get() const{return p;}
    T* operator->() const{return p;}
    explicit operator bool() const{return p!=nullptr;}
    void Reset(){p=nullptr;}
};
struct Rec {ComPtr<ID3D12Resource> Resource;UINT Mip=0;bool Valid=false; };
struct FrameResources {
    vector<Rec> MaterialTextures;
    MaterialSlotWords MaterialActiveSlots{}; bool MaterialTableInitialized=false;
    ComPtr<int> Heap;
};
struct RaytracingGeometry { int GraphProgramID; unsigned GraphMaterial; };
std::array<vector<int>,17> graphSlots;
struct MaterialManager {
    static const vector<int>* GetGraphTextureSlots(unsigned m){return m%17==16?nullptr:&graphSlots[m%17];}
};
std::array<ID3D12Resource,281> resources;
unsigned epoch=0, visits=0;
struct TextureManager{
    static ComPtr<ID3D12Resource> GetDataTextureResource(int i) {
        return {(i+epoch)%19==0?nullptr:&resources[(i+epoch*7)%resources.size()]};
    }
    static ComPtr<ID3D12Resource> GetTextureResource(int i,UINT* mip) {
        *mip=(i+epoch)%7;
        return {(i+epoch)%13==0?nullptr:&resources[(i+epoch*11)%resources.size()]};
    }
};
using Writes=vector<std::tuple<unsigned,ID3D12Resource*,unsigned>>;
using Tracks=vector<std::pair<ID3D12Resource*,int>>;
Writes writes;
int failRemaining=-1;
void recordTrack(Tracks& t,ID3D12Resource* r,int state){
    if(failRemaining==0)throw 7;
    if(failRemaining>0)--failRemaining;
    t.emplace_back(r,state);
}

unsigned Cpu(int*,unsigned index){return index;}
void TextureSrv(ID3D12Resource* r,unsigned index,unsigned mip){writes.emplace_back(index,r,mip);}
"""
tail = r"""
void oracle(FrameResources& f,const vector<RaytracingGeometry>& g,Tracks& t){
    std::array<int,kMaterialTextureCount> w{};
    bool any=false;
    for(auto x:g){
        int p=x.GraphProgramID-base;
        if(p<0 || p>=int(w.size()))continue;
        any=true;w[p]=2;
        if(auto* v=MaterialManager::GetGraphTextureSlots(x.GraphMaterial)){
            for(int s:*v)if(s>=0 && s<int(w.size()) && w[s]==0)w[s]=1;
        }
    }
    if(!any && f.MaterialTextures.empty())return;
    f.MaterialTextures.resize(w.size());
    for(unsigned i=0;i<w.size();++i){
        unsigned mip=0;ComPtr<ID3D12Resource> r;
        if(w[i]==1)r=TextureManager::GetTextureResource(i+base,&mip);
        if(w[i]==2)r=TextureManager::GetDataTextureResource(i+base);
        if(r && (r->desc.Dimension!=3 || r->desc.DepthOrArraySize!=1)){r.Reset();mip=0;}
        auto& old=f.MaterialTextures[i];
        if(!old.Valid || old.Mip!=mip || r.Get()!=old.Resource.Get()){
            TextureSrv(r.Get(),kMaterialTextureDescriptors+i,mip);
            old={r,mip,true};
        }
        if(w[i]==1)recordTrack(t,r.Get(),D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
}
int main(){
    std::mt19937 rng(12357);
    FrameResources a[3]{},b[3]{};
    for(unsigned i=0;i<resources.size();++i){
        if(i%9==0)resources[i].desc.Dimension=4;
        if(i%17==0)resources[i].desc.DepthOrArraySize=2;
    }
    for(unsigned j=0;j<graphSlots.size();++j)
        graphSlots[j]={-1,512,0,63,64,127,128,511,int((j*33)%512),int((j*33)%512)};
    // The barrier tracker may throw while allocating. A later call must repair
    // partially initialized heaps AND slots introduced by an interrupted update.
    for(unsigned first=0;first<2;++first){
        FrameResources ref{},candidate{};
        auto compare=[&](const vector<RaytracingGeometry>& g,int fail){
            Tracks expected,actual;
            writes.clear();failRemaining=fail;bool e=false;
            try{oracle(ref,g,expected);}catch(int){e=true;}
            auto w=writes;
            writes.clear();failRemaining=fail;bool v=false;
            try{WriteMaterialTextureTable(candidate,g,[&](auto* r,int state){recordTrack(actual,r,state);});}
            catch(int){v=true;}
            failRemaining=-1;
            assert(e==v && writes==w && expected==actual);
            assert(ref.MaterialTextures.size()==candidate.MaterialTextures.size());
            for(unsigned j=0;j<ref.MaterialTextures.size();++j){
                auto& x=ref.MaterialTextures[j];auto& y=candidate.MaterialTextures[j];
                assert(x.Valid==y.Valid && x.Mip==y.Mip && x.Resource.Get()==y.Resource.Get());
            }
        };
        if(first)compare({{base+351,16}},-1);
        compare({{base+5,4}},2);
        compare({},-1);
        compare({{base+45,3}},-1);
    }
    unsigned total=0, legacy=0, current=0;
    for(unsigned n=0;n<1200;++n){
        unsigned slot=n%3;
        if(n%97==0){a[slot]={};b[slot]={};} // slot-local heap recreation
        if(n%5==0)++epoch;
        vector<RaytracingGeometry> g;
        unsigned count=n<6?0:n%19==1?512:n%7==0?0:1+rng()%12;
        for(unsigned j=0;j<count;++j){
            int program=count==512?int(j):int(rng()%538)-13;
            g.push_back({base+program,static_cast<unsigned>(rng()%17u)});
        }
        if(n%11==0)g.push_back({-1,16});
        writes.clear();Tracks expect,actual;
        oracle(a[slot],g,expect);
        auto saved=writes;
        if(!a[slot].MaterialTextures.empty())legacy+=512;
        writes.clear();visits=0;
        WriteMaterialTextureTable(b[slot],g,[&](auto* r,int state){actual.emplace_back(r,state);});
        current+=visits;
        assert(writes==saved && actual==expect);
        auto& x=a[slot].MaterialTextures;auto& y=b[slot].MaterialTextures;
        assert(x.size()==y.size());
        for(unsigned j=0;j<x.size();++j){
            assert(x[j].Valid==y[j].Valid && x[j].Mip==y[j].Mip && x[j].Resource.Get()==y[j].Resource.Get());
        }
        total+=x.size();
    }
    std::printf("1200 frames, %u descriptor states equal, slot visits %u -> %u\n",total,legacy,current);
    std::fflush(stdout);
    return !(current < legacy/3);
}
"""
with tempfile.TemporaryDirectory() as td:
    cpp = Path(td)/'material.cpp'
    cpp.write_text(preamble + func + tail)
    exe = Path(td)/'check'
    subprocess.run(shlex.split(os.environ.get('CXX','c++')) + ['-std=c++20','-O2',str(cpp),'-o',str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
