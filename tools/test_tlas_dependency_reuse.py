"""Compare production TLAS reuse against exact per-instance descriptors + geometry-content oracle.
This is a CPU command-selection and barrier-contract check, not a DXR runtime benchmark.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
src=(ROOT/"source/rendering/raytracing.cpp").read_text(encoding="utf-8-sig")
start=src.index('        const size_t instanceBytes = instances.size()')
gate=src[start:src.index('        if (!sameInstances)',start)]
# Ensure every relevant successful write stamps the BLAS and preserves its UAV visibility.
assert src.count("level.Revision = ++g_BlasRevision;")==2
assert src.count("geometryReads.CompleteBuild(level);")==2
assert "m_FinishBarriers.push_back(CD3DX12_RESOURCE_BARRIER::UAV(level.Result.Get()));" in src
compact=src[src.index("void ApplyPendingCompaction"):src.index("void QueryCompaction")]
assert compact.index("level.Revision = ++g_BlasRevision;") < compact.index("CopyRaytracingAccelerationStructure(")
assert compact.index("frame.Retired.push_back(level.Result)") < compact.index("level.Result = move(compacted)")
assert "CD3DX12_RESOURCE_BARRIER::UAV(level.Result.Get())" in compact
build=src[src.index("bool BuildScene("):src.index("void FindSunDirection()")]
assert build.index("geometryReads.Finish();") < build.index("const size_t instanceBytes") < build.index("BuildRaytracingAccelerationStructure(")
assert build.index("CD3DX12_RESOURCE_BARRIER::UAV(frame.TopLevel.Get())") < build.rindex("frame.BuiltBlasRevision = g_BlasRevision;")
assert 'level.LastSeen = g_Serial;' in src and 'if (bottom.LastSeen == g_Serial)' in build
assert build.index("if (!BuildBottomLevel(") < build.index('instances.push_back(instance);')
STUB=r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <random>
#include <vector>
using UINT64=uint64_t;
using Desc=std::array<uint8_t,64>;
struct Version {UINT64 n{};static inline unsigned long long reads{};bool operator>(UINT64 other)const{++reads;return n>other;}};
struct Bottom {Version Revision; UINT64 contents, address;};
using Cache=std::map<unsigned,Bottom>; using Node=Cache::value_type;
struct Frame {
 bool Instances=false,TopLevel=false; std::vector<Desc> BuiltInstances; UINT64 BuiltBlasRevision=0;
 std::vector<UINT64> expectedContents; UINT64 legacy{}, attempts{}, builds{},oldBuilds{};
};
UINT64 g_BlasRevision=1;
bool Production(Frame& frame,const std::vector<Desc>& instances,const std::vector<Node*>& pendingBlas){
"""
TEST=r"""
return false;}
struct Model {
 Cache cache; std::array<Frame,3> slots{}; UINT64 changes=0,total=0;
 void change(unsigned key, bool relocated=false,bool reuseAddress=false){
    auto& b=cache[key];b.Revision={++g_BlasRevision};b.contents=++changes;
    if(!b.address||relocated)b.address=reuseAddress?0xc00u:0x1000u+16*key+65536u*changes;
 }
 bool issue(unsigned slot,const std::vector<unsigned>& keys,UINT64 attributes,bool success=true,bool wrap=false){
   ++total;Frame& f=slots[slot];std::vector<Node*> pending;std::vector<Desc> instances;
   std::vector<UINT64> content;
   for(size_t i=0;i<keys.size();++i){
     if(!cache.count(keys[i]))change(keys[i]);auto it=cache.find(keys[i]);pending.push_back(&*it);
     Desc d{};std::memcpy(d.data()+56,&it->second.address,8);
     // Changing contents of any transform/ID/mask/flags offset must not be mistaken for equality.
     if(attributes)d[attributes%56]=static_cast<uint8_t>((attributes>>8)%255+1);
     instances.push_back(d);content.push_back(it->second.contents);
   }
   const bool same=f.Instances && f.BuiltInstances==instances;
   const bool exact=f.TopLevel && same && f.expectedContents==content;
   const bool oldSkip=f.TopLevel&&same&&f.legacy==g_BlasRevision;
   const auto oldVersion=f.BuiltBlasRevision;const auto beforeReads=Version::reads;
   bool skip=Production(f,instances,pending);
   assert(!skip||exact); if(!wrap)assert(skip==exact);
   assert(!oldSkip||skip);
   if(oldVersion==g_BlasRevision || !same || !f.TopLevel)assert(Version::reads==beforeReads);
   if(skip){assert(f.BuiltBlasRevision==g_BlasRevision);}
   else{
     ++f.attempts;
     if(!success){if(!same)f.BuiltInstances.clear();return false;}
     f.TopLevel=f.Instances=true;f.BuiltInstances=instances;f.expectedContents=content;
     f.BuiltBlasRevision=g_BlasRevision;++f.builds;
   }
   if(!oldSkip){++f.oldBuilds;f.legacy=g_BlasRevision;}
   return skip;
 }
};
int main(){
 Model simple;std::vector<unsigned> stat{1,2,1},animate{5,6,5,7};simple.issue(0,stat,0);
 for(unsigned i=0;i<300;++i){
   simple.change(5);simple.issue(1,animate,0); // another slot, different BLAS
   assert(simple.issue(0,stat,0)); // its TLAS/BLAS contents are unchanged
 }
 assert(simple.slots[0].builds==1 && simple.slots[0].oldBuilds==301);
 printf("Static slot alternating with another slot's deforming geometry: %llu -> %llu TLAS builds.\n",
        (unsigned long long)simple.slots[0].oldBuilds,(unsigned long long)simple.slots[0].builds);
 simple.change(1);assert(!simple.issue(0,stat,0)); // in-place same-address refit
 simple.change(1,true);assert(!simple.issue(0,stat,0)); // compaction address
 simple.change(1,true,true);assert(!simple.issue(0,stat,0)); // force VA reuse
 simple.change(2,true,true);assert(!simple.issue(0,stat,0));
 simple.change(1,true,true);assert(!simple.issue(0,stat,0)); // new content, unchanged address bytes
 for(unsigned i=0;i<56;++i){assert(!simple.issue(0,stat,256u*56u+i));}
 simple.change(1);assert(!simple.issue(0,stat,0,false));assert(!simple.issue(0,stat,0,true));
 Model m;std::mt19937 r(1294);std::vector<unsigned> scene[3]={{1,4,7,8,1},{2,4,7},{3,7,7,4}};
 for(unsigned i=0;i<16000;++i){
   auto slot=r()%3;auto& keys=scene[slot];auto op=r()%14;UINT64 attr=0;
   if(op<3)m.change(r()%20); // static/clustered build or refit
   else if(op==3)m.change(r()%20,true); // compaction
   else if(op==4){keys[r()%keys.size()]=r()%20;} // change referenced set
   else if(op==5 && keys.size()<9)keys.push_back(r()%20);
   else if(op==6 && keys.size()>1)keys.pop_back();
   else if(op==7)std::reverse(keys.begin(),keys.end());
   else if(op==8)attr=r();
   else if(op==9)m.slots[slot].TopLevel=false;
   else if(op==10)m.slots[slot].Instances=false;
   m.issue(slot,keys,attr,(r()&31u)!=0);
 }
 // No false reuse across a 64-bit counter wrap; conservative extra builds are allowed.
 g_BlasRevision=std::numeric_limits<UINT64>::max()-2;Model overflow;
 overflow.change(0);overflow.issue(0,{0},0);
 overflow.change(1);assert(overflow.issue(0,{0},0));
 overflow.change(1);assert(!overflow.issue(0,{0},0,true,true));
 overflow.change(0);assert(!overflow.issue(0,{0},0,true,true));
 printf("%llu ordered requests; same-address updates, unrelated slots, retirement/address reuse, mutable "
        "descriptor bytes, duplicates, failures, missing resources and epoch wrap verified.\n",
        (unsigned long long)(simple.total+m.total+overflow.total));
}
"""
with tempfile.TemporaryDirectory() as d:
    cpp=Path(d)/"t.cpp";exe=Path(d)/"test";cpp.write_text(STUB+gate+TEST)
    subprocess.run([os.environ.get("CXX","c++"),"-std=c++20","-O2",str(cpp),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
