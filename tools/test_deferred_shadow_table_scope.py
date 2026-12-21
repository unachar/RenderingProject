"""Record the production deferred and full glass table scopes; validate exact states and restores.
No GPU timing estimate. Graph textures are sampled in pixel stage, never as UAVs here.
"""
from pathlib import Path
import os,shlex,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1]
src=(ROOT/'source/rendering/raytracing.cpp').read_text(encoding='utf-8-sig')
begin=src[src.index('static bool BeginSurfaceTableRead('):src.index('bool Raytracing::IsReadingSkinnedVerticesForGlass')]
end=src[src.index('void Raytracing::EndGlassRead('):src.index('void Raytracing::BindLighting(')]
render=(ROOT/'source/rendering/postprocesspass.cpp').read_text(encoding='utf-8-sig')
model=(ROOT/'source/rendering/scenepasses.cpp').read_text(encoding='utf-8-sig')
assert 'Raytracing::BeginDeferredShadowRead(' in render and 'Raytracing::BeginGlassRead(' not in render
assert 'Raytracing::BeginGlassRead(' in model and 'Raytracing::BeginDeferredShadowRead(' not in model
assert 'RayShadowMaterial.hlsli' in (ROOT/'shader/hlsl/DeferredLightingPS.hlsl').read_text()
assert 'GeometryGlass.hlsli' not in (ROOT/'shader/hlsl/DeferredLightingPS.hlsl').read_text()
CPP=r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <random>
#include <set>
#include <vector>
using namespace std;using UINT=unsigned;using D3D12_RESOURCE_STATES=unsigned;
constexpr unsigned D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE=1,D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE=2,
 D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER=4,D3D12_RESOURCE_STATE_UNORDERED_ACCESS=32;
struct ID3D12Resource{unsigned state,rest,enters;};
struct Ref{ID3D12Resource*r{};ID3D12Resource*Get()const{return r;}explicit operator bool()const{return r;}};
struct D3D12_RESOURCE_BARRIER{ID3D12Resource*r;unsigned from,to;};
struct CD3DX12_RESOURCE_BARRIER{static D3D12_RESOURCE_BARRIER Transition(ID3D12Resource*r,unsigned a,unsigned b){return{r,a,b};}};
struct ID3D12GraphicsCommandList{
 unsigned count=0,batches=0;
 void ResourceBarrier(unsigned n,const D3D12_RESOURCE_BARRIER*list){++batches;
    assert(n);for(unsigned i=0;i<n;i++){auto b=list[i];assert(b.r->state==b.from&&b.from!=b.to);
        b.r->state=b.to;++b.r->enters;++count;}}
};
struct RaytracingGeometry{Ref Vertices,Indices,ShadowTexture,Texture;unsigned VertexState{},IndexState{};struct{unsigned StrideInBytes;}VertexView;};
struct Frame{bool GlassReading=false,GlassReady=true;vector<D3D12_RESOURCE_BARRIER>GlassRestore;
 set<ID3D12Resource*>GlassSkinnedVertices;vector<RaytracingGeometry>SceneGeometry;
 vector<pair<UINT,bool>>BinaryShadowAlphaSlots,TransmissionShadowSlots;};
constexpr unsigned kFrameCount=3;bool g_Active=true;Frame g_Frames[kFrameCount];
struct GraphicsDevice{static inline unsigned n=0;static unsigned GetFrameIndex(){return n;}};
struct Raytracing{static void BeginGlassRead(ID3D12GraphicsCommandList*);static bool BeginDeferredShadowRead(ID3D12GraphicsCommandList*);
static void EndGlassRead(ID3D12GraphicsCommandList*);};
@BEGIN@
@END@
struct Totals{uint64_t full{},narrow{},scenes{},readable{};};
void trial(unsigned id,unsigned n,bool sparse,Totals& totals){
 std::mt19937 rng(1871u+id);GraphicsDevice::n=id%kFrameCount;auto& frame=g_Frames[GraphicsDevice::n];
 frame={};frame.GlassReady=(id%17)!=0;g_Active=(id%11)!=0;
 vector<ID3D12Resource> verts(n+1),idx(n+1),tex(3);
 for(unsigned j=0;j<=n;j++){
   unsigned v=sparse?4u:array<unsigned,6>{4,32,8,7,5,1}[j%6],ix=sparse?8u:array<unsigned,5>{8,32,3,9,11}[j%5];
   verts[j]={v,v,0};idx[j]={ix,ix,0};
 }
 tex[0]={1,1,0};tex[1]={3,3,0};tex[2]={3,3,0};
 set<ID3D12Resource*> expected,all,actualReads;
 for(unsigned j=0;j<n;j++){
   auto& g=frame.SceneGeometry.emplace_back();bool isAlpha=sparse?j==0:j%5==rng()%7;
   bool trans=!isAlpha&&(sparse?j==1:j%7==rng()%9);bool cluster=(rng()%6==0);
   if(!sparse && id%13==0)isAlpha=trans=false;
   g.Vertices.r=sparse?&verts[j]:&verts[rng()%(n+1)];g.VertexState=g.Vertices.r->rest;
   if(sparse || rng()%7){g.Indices.r=sparse?&idx[j]:&idx[rng()%(n+1)];g.IndexState=g.Indices.r->rest;}
   g.VertexView.StrideInBytes=sparse?32:array<unsigned,5>{12,16,24,32,48}[rng()%5];
   if(sparse || rng()%3)g.Texture.r=&tex[rng()%2];
   if(!sparse && rng()%5==0)g.ShadowTexture.r=&tex[2];
   if(isAlpha)frame.BinaryShadowAlphaSlots.emplace_back(j,cluster);
   if(trans)frame.TransmissionShadowSlots.emplace_back(j,cluster);
   if(g.Vertices&&(g.VertexState&3)!=3)all.insert(g.Vertices.r);
   if(g.Indices&&(g.IndexState&3)!=3)all.insert(g.Indices.r);
   if(!isAlpha&&!trans)continue;
   const bool vertex=(g.VertexView.StrideInBytes>=32 && (g.Texture||g.ShadowTexture))
                     || (trans&&g.VertexView.StrideInBytes>=24);
   if(vertex)actualReads.insert(g.Vertices.r);
   if((vertex||cluster)&&g.Indices)actualReads.insert(g.Indices.r);
   if(g.Texture||g.ShadowTexture)actualReads.insert(g.ShadowTexture?g.ShadowTexture.r:g.Texture.r);
 }
 for(auto*r:actualReads)if(!(r->rest&1))expected.insert(r);
 ID3D12GraphicsCommandList cmd;bool active=g_Active&&frame.GlassReady;
 Raytracing::BeginGlassRead(&cmd);if(active){
   for(auto*p:all)assert((p->state&3)==3);
   // Deferred may not take ownership of a full table scope already open.
   assert(!Raytracing::BeginDeferredShadowRead(&cmd));assert(frame.GlassReading);
 }
 Raytracing::EndGlassRead(&cmd);assert(!frame.GlassReading && frame.GlassRestore.empty());
 assert(cmd.count==(active?2*all.size():0));const auto broad=cmd.count;
 for(auto& v:verts){assert(v.state==v.rest);v.enters=0;}for(auto& i:idx){assert(i.state==i.rest);i.enters=0;}
 cmd={};bool began=Raytracing::BeginDeferredShadowRead(&cmd);
 assert(began==(active&&(!frame.BinaryShadowAlphaSlots.empty()||!frame.TransmissionShadowSlots.empty())));
 if(began){for(auto*r:actualReads)assert((r->state&1)!=0);
     for(auto& v:verts)assert(v.enters==expected.count(&v));for(auto& i:idx)assert(i.enters==expected.count(&i));
     assert(!Raytracing::BeginDeferredShadowRead(&cmd));Raytracing::EndGlassRead(&cmd);}
 assert(!frame.GlassReading && frame.GlassRestore.empty() && frame.GlassSkinnedVertices.empty());
 if(!active)assert(cmd.count==0);
 assert(cmd.count==(active?2*expected.size():0)&&cmd.count<=broad);
 for(auto&v:verts)assert(v.state==v.rest);for(auto&i:idx)assert(i.state==i.rest);
 for(auto&t:tex)assert(t.state==t.rest && !t.enters);
 totals.scenes++;totals.full+=broad;totals.narrow+=cmd.count;totals.readable+=began?actualReads.size():0;
}
int main(){
 Totals total{};for(unsigned i=0;i<8192;i++)trial(i,(i*11)%124,false,total);
 Totals sparse{};trial(1,4096,true,sparse);
 assert(sparse.full==16384 && sparse.narrow==8);
 printf("4096 separate VB/IB pairs, one alpha and one transmissive: %llu -> %llu enter+restore barriers.\n",
  (unsigned long long)sparse.full,(unsigned long long)sparse.narrow);
 printf("%llu mixed scopes: %llu -> %llu enter+restore barriers, %llu resources proved pixel-readable; full/transparent path unchanged.\n",
  (unsigned long long)total.scenes,(unsigned long long)total.full,(unsigned long long)total.narrow,(unsigned long long)total.readable);
}
"""
with tempfile.TemporaryDirectory() as d:
 p=Path(d);cpp=p/'verify.cpp';cpp.write_text(CPP.replace('@BEGIN@',begin).replace('@END@',end))
 subprocess.run([*shlex.split(os.environ.get('CXX','c++')),'-std=c++17','-O2',*shlex.split(os.environ.get('CXXFLAGS','')),cpp,'-o',p/'verify'],check=True)
 subprocess.run([p/'verify'],check=True)
