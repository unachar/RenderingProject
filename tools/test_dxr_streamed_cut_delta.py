"""Run the streamed DXR arena's actual placement and rebuild phase against a simple ordered oracle.
D3D buffers/page lookups are recorders. Optional --baseline-ref compiles an earlier production phase too.
"""
import argparse, os, shlex, subprocess, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FILE = 'source/rendering/raytracing.cpp'
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--baseline-ref')
args = parser.parse_args()

def between(s, a, b):
    start = s.index(a)
    return s[start:s.index(b, start)]

def extract(source):
    arena = between(source, '    struct RangeAllocator', '    struct StreamedRayGeometry')
    # Count ordered-tree comparisons in the cluster map only, not in its two free-range allocators.
    arena = arena.replace('map<uint32_t, Placement> Clusters;', 'map<uint32_t, Placement, ById> Clusters;')
    assert 'ById> Clusters' in arena
    job = between(source, '    struct RayAssembleJob', '    bool EnsureAssemblePipeline')
    retire = between(source, '    void RetireArena(', '    // アリーナを新しい')
    body = between(source, '    bool UpdateStreamedRayArena(', '        // 現在の配置を三角形の順に')
    body = body.replace('StaticMeshData& mesh)', 'vector<RayAssembleJob>& jobs)')
    body = body.replace('vector<RayAssembleJob> jobs;', 'jobs.clear();')
    body = body.replace('vector<uint8_t> wanted;', 'vector<uint8_t, CountBytes<uint8_t>> wanted;')
    return arena + job + retire, body

PREFIX = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <climits>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <span>
#include <tuple>
#include <vector>
#ifdef NDEBUG
#error Test assertions require an assertions-enabled build
#endif
using namespace std;
using UINT=uint32_t; using UINT64=uint64_t;
static size_t comparisons=0, bitmap=0;
struct ById { bool operator()(uint32_t a,uint32_t b)const{++comparisons;return a<b;} };
template<typename T> struct CountBytes : allocator<T>{
 using value_type=T;template<class U>struct rebind{using other=CountBytes<U>;};
 T* allocate(size_t n){bitmap+=n*sizeof(T);return allocator<T>{}.allocate(n);}
};
using ID3D12Resource=unsigned; template<class T>using ComPtr=T;
using ID3D12GraphicsCommandList=int;
struct FrameResources{vector<unsigned> Retired;};
struct StaticModelVertex{char data[48];};
struct XMFLOAT3{float x,y,z;};
constexpr UINT kClusterGeometryValueMask=0x7FFFFFu;
enum {D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_STATE_UNORDERED_ACCESS};
struct Effects {
 vector<unsigned> inspected;
 vector<tuple<UINT64,int,int,wstring>> buffers;
 unsigned pageFail=~0u, bufferFailAt=0, nextToken=1;
};
static Effects env;
bool EnsureAssemblePipeline(){return true;}
bool EnsureBuffer(unsigned& r,UINT64 n,int heap,int state,const wchar_t* name){
 env.buffers.emplace_back(n,heap,state,name);
 if(env.buffers.size()==env.bufferFailAt)return false;
 r=env.nextToken++;return true;
}
namespace VirtualGeometryCompression{constexpr uint32_t ClusterFlag=4;}
struct VirtualGeometryGPUCluster{UINT VertexCount,TriangleCount,PageIndex,VertexOffset,TriangleOffset,Flags;};
namespace VirtualGeometryGPU{struct PackedAsset{
 struct Lookup{
   uint32_t limit=0;size_t size()const{return limit;}
   VirtualGeometryGPUCluster operator[](uint32_t id)const{
     assert(id<limit);return {1+id%39,1+(id*17)%127,id,id*59,id*77,id%2?4u:0u};
   }
 }Clusters;
};}
namespace VirtualGeometryStreaming{
 enum class PageState{Resident=1};
 struct PageInfo{uint32_t State,Slot;};constexpr UINT MaximumSlots=2048;
 bool InspectPage(UINT p,PageInfo& info){env.inspected.push_back(p);
 info={1,p%2039};return p!=env.pageFail;}
}
"""
ORACLE = r"""
        if (!full)
        {
            // Reference two-set difference, deliberately independent of the candidate cursor logic.
            const set<uint32_t> desired(clusters.begin(), clusters.end());
            vector<uint32_t> removed;
            for (const auto& [id, p] : arena.Clusters)
                if (!desired.contains(id)) removed.push_back(id);
            for (const uint32_t id : removed) {
                const auto p = arena.Clusters.at(id);
                RayAssembleJob clear;
                clear.Flags=2; clear.TriangleCount=p.TriangleCount; clear.OutputTriangle=p.TriangleStart;
                jobs.push_back(clear);
                arena.VertexRanges.Release(p.VertexStart,p.VertexCount);
                arena.TriangleRanges.Release(p.TriangleStart,p.TriangleCount);
                arena.Clusters.erase(id);
            }
            for(const uint32_t id : clusters) {
                if(!arena.Clusters.contains(id) && !addCluster(id)) {full=true;break;}
            }
        }
"""

TESTS = r"""
struct World {StreamedRayArena arena{}; FrameResources frame;unsigned nextToken=1;};
static size_t checks=0,fullBuilds=0, failures=0, jobsChecked=0;
static pair<size_t,size_t> work;
static vector<array<UINT,8>> jobWords(const vector<RayAssembleJob>& js){
 vector<array<UINT,8>> out;
 for(auto j:js)out.push_back({j.Slot,j.VertexOffset,j.TriangleOffset,j.Flags,j.VertexCount,j.TriangleCount,j.OutputVertex,j.OutputTriangle});
 return out;
}
static void compareArena(const StreamedRayArena& a,const StreamedRayArena& b){
 assert(tie(a.Vertices,a.Indices,a.Positions,a.ClusterInputs,a.TableEntries,a.TableBytes,a.Version)==
        tie(b.Vertices,b.Indices,b.Positions,b.ClusterInputs,b.TableEntries,b.TableBytes,b.Version));
 auto eq=[](const RangeAllocator& x,const RangeAllocator& y){
  assert(x.Capacity==y.Capacity && x.Free==y.Free && x.HighWater()==y.HighWater());};
 eq(a.VertexRanges,b.VertexRanges);eq(a.TriangleRanges,b.TriangleRanges);
 assert(a.Clusters.size()==b.Clusters.size());
 auto p=b.Clusters.begin();for(const auto& [id,v]:a.Clusters){
  auto& [rid,rv]=*p++;assert(id==rid);
  assert(tie(v.VertexStart,v.TriangleStart,v.VertexCount,v.TriangleCount)==
         tie(rv.VertexStart,rv.TriangleStart,rv.VertexCount,rv.TriangleCount));
 }
}
static void step(World& actual,World& oracle,const vector<uint32_t>& ids,bool ci,
                 unsigned pageFail=~0u,unsigned bufferFail=0,bool command=true){
 VirtualGeometryGPU::PackedAsset geo;geo.Clusters.limit=ids.empty()?1:ids.back()+1;
 int cmd=1;auto c=command?&cmd:nullptr;vector<RayAssembleJob> aj,bj;
 env={};env.nextToken=actual.nextToken;env.pageFail=pageFail;env.bufferFailAt=bufferFail;
 Effects start=env; const unsigned pageBase=13;comparisons=bitmap=0;
 auto ok=UpdateStreamedRayArena(c,actual.frame,geo,pageBase,ids,actual.arena,ci,aj);
 work={bitmap,comparisons};Effects observed=env;actual.nextToken=env.nextToken;
 env=start;assert(env.nextToken==oracle.nextToken);
 auto ref=reference(c,oracle.frame,geo,pageBase,ids,oracle.arena,ci,bj);
 oracle.nextToken=env.nextToken;
 assert(ok==ref && observed.buffers==env.buffers && observed.inspected==env.inspected);
 assert(actual.frame.Retired==oracle.frame.Retired && oracle.nextToken==actual.nextToken);
 assert(jobWords(aj)==jobWords(bj)); compareArena(actual.arena,oracle.arena);
 ++checks;jobsChecked+=aj.size();fullBuilds+=!observed.buffers.empty();failures+=!ok;
}
int main(){
 // Ordered unique IDs are the contract of SelectResidentRayClusters. Alternate cuts, partial/full
 // replacement, holes, forced reconfiguration, missing pages, failed buffer creation and retries.
 for(unsigned seed=0;seed<29;++seed){
  World a,b; mt19937 rng(seed);bool ci=false;set<UINT> cut;
  for(UINT i=0;i<90;++i)cut.insert(rng()%240);
  for(UINT f=0;f<120;++f){
   if(f%23==0)ci=!ci;
   if(f%29==0)cut.clear();
   for(UINT n=0;n<=f%13;++n){auto id=rng()%576;if(!cut.erase(id))cut.insert(id);}
   vector<UINT> ids(cut.begin(),cut.end());
   step(a,b,ids,ci,(f%11==2 && !ids.empty())?13+ids.back():~0u,
        f%13==3 ? 1+rng()%3:0,f%37!=9);
   if(f%13==3)step(a,b,ids,ci); // recovery after a failed ensure/arena reset
  }
 }
 World a,b;vector<UINT> cut;
 step(a,b,cut,false);
 for(unsigned i=0;i<4096;++i)cut.push_back(i*128);
 step(a,b,cut,true);
 for(unsigned i=0;i<cut.size();i+=64)++cut[i];
 step(a,b,cut,true);
 cout<<"checks="<<checks<<" job records="<<jobsChecked<<" allocations/rebuild cases="<<fullBuilds
     <<" failed calls="<<failures<<" sparse 4096 with 64 replaced: bitmap_bytes="<<work.first
     <<" map_comparisons="<<work.second<<"\n";
 if(REQUIRE_IMPROVEMENT){assert(work.first==0 && work.second<4096);}
}
"""

def run(source, improve):
    declarations, body = extract(source)
    # Make the reference phase independent of any optimized insertion hint.
    old = body.replace('bool UpdateStreamedRayArena(', 'bool reference(')
    add = old.index('const auto addCluster')
    old = old[:add] + old[add:].replace('uint32_t id, auto hint', 'uint32_t id', 1)
    old = old.replace('arena.Clusters.emplace_hint(hint, id, placement);', 'arena.Clusters[id] = placement;')
    old = old.replace('!addCluster(id, arena.Clusters.end())', '!addCluster(id)')
    old = old[:old.index('        if (!full)')] + ORACLE + old[old.index('        if (full)'):]
    suffix = '\n        return true;\n    }\n'
    code = PREFIX + declarations + body + suffix + old + suffix + TESTS
    with tempfile.TemporaryDirectory() as d:
        p=Path(d); (p/'test.cpp').write_text(code)
        subprocess.run([os.environ.get('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra',
                        *shlex.split(os.environ.get('CXXFLAGS','')),
                        '-DREQUIRE_IMPROVEMENT='+str(int(improve)),str(p/'test.cpp'),'-o',str(p/'test')], check=True)
        subprocess.run([str(p/'test')],check=True)

if args.baseline_ref:
    run(subprocess.check_output(['git','show',f'{args.baseline_ref}:{FILE}'],cwd=ROOT,text=True),False)
run((ROOT/FILE).read_text(encoding='utf-8-sig'),True)
