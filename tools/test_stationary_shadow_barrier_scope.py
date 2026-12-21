"""Record the production VSM stationary-cache transitions against an array-state oracle.
No Windows/driver timing: a subresource count is not a number of GPU transactions or ms.
"""
import os
import re
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = ROOT / "source/rendering"
passes = (SRC/"scenepasses.cpp").read_text(encoding="utf-8-sig")
begin = passes[passes.index("bool ScenePasses::BeginShadowPass("):passes.index("void ScenePasses::EndShadowPass()")]
end = passes[passes.index("void ScenePasses::EndStaticShadowPass("):passes.index("bool ScenePasses::RestoreStaticShadowDepth")]
prep = passes[passes.index("bool ScenePasses::PrepareStaticShadowCache"):passes.index("void ScenePasses::EndStaticShadowPass")]
main=(SRC/"framepipeline.cpp").read_text(encoding="utf-8-sig")
# Guard the actual mip/plane/view contract and draw/copy order as well as both barrier calls.
assert re.search(r'Tex2D\(DXGI_FORMAT_R32_TYPELESS,\s*resolution,\s*resolution,\s*static_cast<UINT16>\(layers\),\s*1\s*,', (SRC/"rendertargets.cpp").read_text())
assert "const auto description = m_ShadowDepthBuffer->GetDesc();" in prep and "view.Texture2DArray.ArraySize = 1;" in prep
assert "view.Texture2DArray.FirstArraySlice = layer;" in prep
flow=main.split("UINT stationarySlice = 0;",1)[1].split("ScenePasses::EndShadowPassBatch();",1)[0]
assert re.search(r'BeginShadowPass\(shadowIndex, false, &stationarySlice\).*?ShadowCasterSubset::Stationary.*?'
                 r'DrawSystem\(RenderPass::ShadowMap, false\).*?EndStaticShadowPass\(stationarySlice\).*?'
                 r'RestoreStaticShadowDepth\(shadowIndex\)', flow, re.S)
# The methods before the first transition (including resource/owner/layer validation), the selected
# DSV and the entire reverse transition are compiled verbatim, not reimplemented by this recorder.
begin=begin[:begin.index("    m_CommandList->RSSetViewports")] + """
    boundHandle = shadowDsvHandle.index; return true;
}
"""
begin=begin.replace("ScenePasses::","")
end=end.replace("ScenePasses::","")
STUB=r"""
#include <array>
#include <cassert>
#include <cstdio>
#include <limits>
#include <random>
using UINT=unsigned;
constexpr UINT ALL=std::numeric_limits<UINT>::max(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=0,
               D3D12_RESOURCE_STATE_DEPTH_WRITE=1, D3D12_DESCRIPTOR_HEAP_TYPE_DSV=2;
struct Desc { UINT DepthOrArraySize=8; };
struct Resource { Desc desc; Desc GetDesc()const{return desc;} };
template<class T> struct Ptr {T* p=nullptr; T* Get()const{return p;} T* operator->()const{return p;}
                              explicit operator bool()const{return p!=nullptr;}};
struct Heap {UINT base;UINT GetCPUDescriptorHandleForHeapStart() const{return base;}} mainHeap{100},staticHeap{200};
struct Device {UINT GetDescriptorHandleIncrementSize(UINT)const{return 1;}} device;
struct D3D12_VIEWPORT {}; struct D3D12_RECT {};
struct CD3DX12_CPU_DESCRIPTOR_HANDLE {UINT index; CD3DX12_CPU_DESCRIPTOR_HANDLE(UINT base,UINT slice,UINT stride):index(base+slice*stride){}};
struct CD3DX12_RESOURCE_BARRIER {Resource* r;UINT before,after,slice;
 static CD3DX12_RESOURCE_BARRIER Transition(Resource* r,UINT a,UINT b,UINT s=ALL){return {r,a,b,s};}};
Resource atlas{},cache{};
Ptr<Resource> m_ShadowDepthBuffer{&atlas},g_StationaryShadowDepth{&cache},g_StationaryShadowOwner{&atlas};
Ptr<Heap> m_DsvHeap{&mainHeap},g_StationaryShadowDsv{&staticHeap}; Device* m_Device=&device;
UINT layer, boundHandle, count; bool valid;
namespace LightingResources {
void SetCurrentShadowPassIndex(UINT){} void UpdateShadowConstantBuffer(){} UINT GetShadowLightCount(){return count;}
bool GetShadowPassInfo(UINT,UINT& l,D3D12_VIEWPORT&,D3D12_RECT&,bool&){l=layer;return valid;}
}
struct List {
 std::array<UINT,8> states{}; unsigned long long barriers{},touched{},oldTouched{};
 void ResourceBarrier(UINT count,const CD3DX12_RESOURCE_BARRIER* b) {
   assert(count==1 && b->r==&cache && b->slice==layer && b->slice<cache.desc.DepthOrArraySize);
   assert(states[b->slice]==b->before && b->before!=b->after);
   states[b->slice]=b->after; ++barriers; ++touched; oldTouched+=cache.desc.DepthOrArraySize;
 }
} list;
List* m_CommandList=&list;
"""
TEST=r"""
int main() {
 std::mt19937 rng(50096); UINT writes=0,regular=0,rejected=0;
 for(UINT trial=0;trial<65536;++trial){
   const UINT layers=trial%8+1;
   atlas.desc.DepthOrArraySize=layers;cache.desc.DepthOrArraySize=layers;
   count=12; UINT page=rng()%16;layer=rng()%layers;valid=rng()%11!=0;
   if(rng()%17==0) layer=layers;
   if(rng()%19==0) cache.desc.DepthOrArraySize=1;
   m_ShadowDepthBuffer.p=rng()%31?&atlas:nullptr;g_StationaryShadowDepth.p=rng()%29?&cache:nullptr;
   m_CommandList=rng()%37?&list:nullptr;m_DsvHeap.p=rng()%32?&mainHeap:nullptr;
   g_StationaryShadowDsv.p=rng()%23?&staticHeap:nullptr;g_StationaryShadowOwner.p=rng()%7?&atlas:nullptr;
   const bool stationary=(rng()&1)==0;
   const bool expected=m_CommandList && m_ShadowDepthBuffer && m_DsvHeap && page<count && valid && layer<layers &&
       (!stationary||(g_StationaryShadowDepth && g_StationaryShadowDsv && g_StationaryShadowOwner.p==&atlas &&
       layer<cache.desc.DepthOrArraySize));
   UINT s=ALL; auto n=list.barriers; boundHandle=ALL;
   bool ok=BeginShadowPass(page,false,stationary?&s:nullptr); assert(ok==expected);
   if(!ok){++rejected;assert(s==ALL && boundHandle==ALL && list.barriers==n);}
   else if(!stationary){++regular;assert(s==ALL && boundHandle==mainHeap.base+1+layer && list.barriers==n);}
   else{
     ++writes;assert(s==layer && boundHandle==staticHeap.base+layer && list.barriers==n+1);
     for(UINT l=0;l<8;++l)assert(list.states[l]==UINT(l==layer));
     EndStaticShadowPass(s); assert(list.barriers==n+2);
   }
   // A full-array SRV can be sampled by the restore immediately after this page.
   for(auto state:list.states)assert(state==D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
 }
 printf("65536 pass starts: %u stationary, %u ordinary, %u rejected; %llu paired-direction barriers. "
        "Referenced depth subresources %llu -> %llu. All array layers readable after each page.\n",
        writes,regular,rejected,list.barriers,list.oldTouched,list.touched);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    cpp=Path(tmp)/"test.cpp"; exe=Path(tmp)/"test"
    cpp.write_text(STUB+begin+end+TEST)
    subprocess.run([os.environ.get("CXX","c++"),"-std=c++17","-O2",str(cpp),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
