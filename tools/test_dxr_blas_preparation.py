"""Compile BuildScene's actual BLAS preparation and instance emission against a deterministic CPU oracle.
Optional --baseline-ref also runs the old production loops; no D3D12 driver calls are modeled.
"""
from pathlib import Path
import argparse, os, shlex, subprocess, tempfile

ROOT = Path(__file__).resolve().parents[1]
FILE = "source/rendering/raytracing.cpp"
source = (ROOT / FILE).read_text(encoding="utf-8-sig")
prefix = r"""
#include <algorithm>
#include "source/rendering/dxrshadowmask.h"
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <random>
#include <vector>
using namespace std;
using UINT=unsigned;
constexpr size_t kMaximumInstances=16384;
struct XMFLOAT3 {float xyz[3];};
struct XMFLOAT4X4 {float xy[16]{}; bool operator==(const XMFLOAT4X4&)const=default;};
XMFLOAT4X4 XMLoadFloat4x4(const XMFLOAT4X4* p){return *p;}
XMFLOAT4X4 XMMatrixTranspose(XMFLOAT4X4 p){return p;}
void XMStoreFloat4x4(XMFLOAT4X4* p,XMFLOAT4X4 v){*p=v;}
static size_t gatherReads,strideTests,flagBytes,flagAllocs;
template<class T> struct Alloc : std::allocator<T>{
  using value_type=T;
  template<class U> struct rebind{using other=Alloc<U>;};
  Alloc()=default;template<class U> Alloc(const Alloc<U>&){}
  T* allocate(size_t n){flagBytes+=n*sizeof(T);++flagAllocs;return std::allocator<T>{}.allocate(n);}
};
struct Stride{unsigned value;operator unsigned()const{++strideTests;return value;}};
struct Res {int id; explicit operator bool()const{return id!=0;} Res* Get(){return this;} const Res* Get()const{return this;}
  Res* operator->(){return this;} void Reset(){id=0;} unsigned GetGPUVirtualAddress()const{return id;}};
struct RaytracingGeometry {
  int id,node,source; bool want; struct {Stride StrideInBytes;}VertexView;
  Res Vertices,Indices; int VertexState,IndexState;bool Deforming,CastShadow; unsigned ShadowMode;
  float Transmission;XMFLOAT4X4 World; const int* ClusterSource;
};
struct Gather:vector<RaytracingGeometry>{
  RaytracingGeometry& operator[](size_t i){++gatherReads;return vector::operator[](i);}
};
using GeometryKey=int; bool UsesClusteredGeometry(GeometryKey){return false;} using VertexSourceKey=int;using ID3D12Resource=Res;
struct Bottom {Res Result{},Scratch{}; unsigned LastBuilt{};};
struct D3D12_RAYTRACING_INSTANCE_DESC {float Transform[12];unsigned InstanceID,InstanceMask,Flags,AccelerationStructure;};
constexpr unsigned D3D12_RAYTRACING_INSTANCE_FLAG_TRIANGLE_CULL_DISABLE=1,D3D12_RAYTRACING_INSTANCE_FLAG_FORCE_NON_OPAQUE=2;
struct RunResult { vector<array<int,3>> log; vector<int> emitted,owned; bool ok=false,trans=false;
 bool operator==(const RunResult&)const=default;};
struct Frame {map<int,Bottom> geometry[2]; vector<map<int,Bottom>::value_type*> PendingBlas;
 vector<uint64_t,Alloc<uint64_t>> PendingQuantizedBits;
 vector<RaytracingGeometry> SceneGeometry;vector<Res> Retired;
 vector<pair<UINT,bool>> BinaryShadowAlphaSlots,TransmissionShadowSlots;bool BinaryShadowNeedsMaterial=false; bool HasTransmittanceShadowCasters=false;};
static unsigned g_Serial=81; static struct {int DeformingBlasRebuildsPerFrame=3;} g_Settings;
static RunResult result;static int failure;static Res packed[34];
struct Reads {
 void Add(const Res* r,int state){result.log.push_back({1,r->id,state});}
 void PrepareUpdate(const Res* r){result.log.push_back({2,r->id,0});}
 void Begin(){result.log.push_back({3,0,0});}
};
// These fixtures model unversioned geometry. The versioned path has its own state/command oracle.
bool HasUnchangedSkinnedBlas(const RaytracingGeometry&, const Bottom&) { return false; }
void KeepPackedSkinInput(Frame&, const RaytracingGeometry&, const Bottom&) { abort(); }
int geometryKey(const RaytracingGeometry& e){return e.node;}
auto& BlasCache(Frame& f,int key){return f.geometry[key%2];}
bool WantsQuantizedVertices(const RaytracingGeometry& e){result.log.push_back({4,e.id,e.want});return e.want;}
int MakeVertexSourceKey(const RaytracingGeometry& e){return e.source;}
map<int,Res*> QuantizeVertexSources(int,Frame&,const map<int,const RaytracingGeometry*>& entries){
 map<int,Res*> output;
 for(auto [key,e]:entries){result.log.push_back({5,key,e->id}); if(key%5)output.emplace(key,&packed[key]);}
 return output;}
bool BuildBottomLevel(int,RaytracingGeometry& e,Bottom& b,Reads&,Frame&,int k,Res* p,unsigned& budget){
 result.log.push_back({6,e.id,p?int(p-packed)+1:0});
 if(e.id==failure)return false;
 if(!b.Result||e.Deforming){b.Result.id=k+23;b.LastBuilt=g_Serial;if(budget)--budget;}return true;}
void QueryCompaction(int,Frame&,int key,Bottom&){result.log.push_back({7,key,0});}
bool materialShadowCaster(const RaytracingGeometry& e){return e.ShadowMode==2||e.ShadowMode==3;}
bool run(Gather& geometry,Frame& frame,vector<D3D12_RAYTRACING_INSTANCE_DESC>& instances){
 int commandList=0;Reads geometryReads;
"""
suffix=r"""
 return true;
}
RunResult oracle(const Gather& g, Frame& f) {
 result={};Reads reads;vector<const RaytracingGeometry*> accepted;
 vector<bool> want;map<int,const RaytracingGeometry*> sources;
 for(const auto& e:g){
   if(accepted.size()==kMaximumInstances)break;
   if(e.VertexView.StrideInBytes.value<12)continue;
   accepted.push_back(&e);auto& b=f.geometry[e.node%2][e.node];bool needed=false;
   if(!b.Result||e.Deforming){reads.Add(e.Vertices.Get(),e.VertexState);reads.Add(e.Indices.Get(),e.IndexState);
     if(b.Result)reads.PrepareUpdate(b.Result.Get());
     if((needed=WantsQuantizedVertices(e)))sources.emplace(e.source,&e);}
   want.push_back(needed);
 }
 reads.Begin();auto ps=QuantizeVertexSources(0,f,sources);unsigned budget=3;
 for(size_t i=0;i<accepted.size();++i){auto e=*accepted[i];auto& b=f.geometry[e.node%2][e.node];Res* p=nullptr;
   if(want[i]&&ps.count(e.source))p=ps[e.source];
   if(!BuildBottomLevel(0,e,b,reads,f,e.node,p,budget))return result;
   if(!e.Deforming&&b.LastBuilt!=g_Serial){if(b.Scratch){f.Retired.push_back(b.Scratch);b.Scratch.Reset();}QueryCompaction(0,f,e.node,b);}
   unsigned mask=e.Transmission>.001f?4:(e.CastShadow?3:2),flags=1;
   if(materialShadowCaster(e)){flags|=2;mask|=(HAS_MASK_CLASSES ? DxrShadowMask::MaterialInstanceBits(e.ShadowMode) : 8u);result.trans|=e.ShadowMode==3;}
   result.emitted.insert(result.emitted.end(),{int(i),e.id,int(mask),int(flags),int(b.Result.GetGPUVirtualAddress())});
   if(!(accepted.size()==g.size()&&g.capacity()<=kMaximumInstances&&g.capacity()<=accepted.size()*2))result.owned.push_back(e.id);
 }
 result.ok=true;if(result.owned.empty())for(auto e:accepted)result.owned.push_back(e->id);
 return result;
}
static_assert(sizeof(XMFLOAT3)==12);
size_t ncases;
struct Counts{size_t reads,strides,bytes,allocs,accepted;};
Counts check(size_t n,unsigned mode,unsigned seed,int fail=-1,Frame* reuse=nullptr) {
 mt19937 rng(seed);static int token;
 Gather g;g.reserve(n+(mode&8? n+5:0)); Frame local,f0;Frame& f=reuse?*reuse:local;
 for(auto& m:f.geometry)m.clear();
 f.TransmissionShadowSlots.clear();f.BinaryShadowAlphaSlots.clear();f.BinaryShadowNeedsMaterial=false;f.HasTransmittanceShadowCasters=false; f.Retired.clear();f.SceneGeometry.clear();
 for(unsigned k=0;k<233;k++)if((mode&64)||rng()%2){auto& b=f.geometry[k%2][k];b.Result.id=k+23;b.Scratch.id=k%5;b.LastBuilt=k%3?g_Serial:g_Serial-1;}
 for(size_t i=0;i<n;i++){RaytracingGeometry e{};e.id=int(i);e.node=int(rng()%233);e.source=rng()%33;
   e.Deforming=!(mode&64)&&((mode&4)||rng()%3==0);e.want=(mode&32)?false:((mode&4)||rng()%3==0);
   unsigned stride=(mode&1)?(rng()%3==0?4:12):48;if(mode&2)stride=(i%997==0)?12:4;
   if(mode&128)stride=4; if(mode&256)stride=i<25?12:4; e.VertexView.StrideInBytes.value=stride;e.Vertices.id=i+1;e.Indices.id=i+2;e.VertexState=int(rng()%2);e.IndexState=1;
   e.Transmission=rng()%3==0?.1f:0;e.ShadowMode=rng()%4;e.CastShadow=rng()%2;e.ClusterSource=&token;
   e.World.xy[0]=float(i);g.push_back(e);}
 failure=fail;for(int k=0;k<2;k++)f0.geometry[k]=f.geometry[k];
 const auto ref=oracle(g,f0);vector<D3D12_RAYTRACING_INSTANCE_DESC> instances;instances.reserve(min(n,kMaximumInstances));
 strideTests=gatherReads=flagBytes=flagAllocs=0;result={};result.ok=run(g,f,instances);result.trans=f.HasTransmittanceShadowCasters;
 for(auto& p:instances)result.emitted.insert(result.emitted.end(),{int(p.InstanceID),int(p.Transform[0]),int(p.InstanceMask),int(p.Flags),int(p.AccelerationStructure)});
 for(const auto& e:f.SceneGeometry){if(e.ClusterSource)abort();result.owned.push_back(e.id);}
 if(!(result==ref)||f.Retired.size()!=f0.Retired.size()) {fprintf(stderr,"mismatch n=%zu mode=%u seed=%u fail=%d\n",n,mode,seed,fail);abort();}
 for(size_t i=0;i<f.Retired.size();i++)if(f.Retired[i].id!=f0.Retired[i].id)abort();
 ++ncases;return {gatherReads,strideTests,flagBytes,flagAllocs,instances.size()};
}
int main(){
 for(unsigned i=0;i<2100;++i)check(i%271,i%128,i,(i%4)?-1:i%267);
 for(size_t n:{0u,1u,63u,64u,65u,16383u,16384u,16385u,40000u})
    for(unsigned m:{0u,1u,2u,4u,8u,32u,64u,65u})check(n,m,m, (m==8&&n>64)?64:-1);
 auto invalid=check(999,128,1);auto tail=check(999,256,1);
 Frame reused;auto capped=check(100000,64,671,-1,&reused);
 auto sparse=check(30000,1,608,-1,&reused);
 auto warm=check(16384,4,672,-1,&reused);
 check(16384,64,673,-1,&reused);
 auto warmed=check(16384,4,672,-1,&reused);
 printf("%zu differential selections; capped 100000 warm-static inputs: gathered references=%zu, stride tests=%zu, quantize scratch requested=%zu B; sparse accepted=%zu; warm quantizing frame scratch allocs=%zu\n",
   ncases,capped.reads,capped.strides,capped.bytes,sparse.accepted,warmed.allocs);
#if EXPECT_OPT
 if(invalid.reads!=999||tail.reads!=1024||tail.strides!=999)return 1;
 if(capped.reads!=2*kMaximumInstances||capped.strides!=kMaximumInstances||capped.bytes||warmed.allocs)return 1;
#endif
}
"""

def exercise(body, expect):
    a = body.index("        // 下記のインスタンス上限")
    b = body.index("        BuildGlassMetadata(frame);", a)
    production = body[a:b].replace("vector<char> wantsQuantized", "vector<char,Alloc<char>> wantsQuantized")
    with tempfile.TemporaryDirectory() as scratch:
        p=Path(scratch)
        (p/'main.cpp').write_text(prefix+production+suffix)
        subprocess.run([os.environ.get("CXX","c++"), "-std=c++20", "-O2", *shlex.split(os.environ.get("CXXFLAGS", "")), "-DEXPECT_OPT="+str(int(expect)), "-DHAS_MASK_CLASSES="+str(int("MaterialInstanceBits(entry" in production)), "-I", str(ROOT), str(p/'main.cpp'), "-o", str(p/'verify')],check=True)
        subprocess.run([str(p/'verify')],check=True)

if __name__=="__main__":
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--baseline-ref")
    args=parser.parse_args()
    if args.baseline_ref:
        exercise(subprocess.check_output(["git","show",args.baseline_ref+":"+FILE],cwd=ROOT).decode("utf-8-sig"),False)
    exercise(source, True)
