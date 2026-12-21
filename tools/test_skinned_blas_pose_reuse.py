"""Exercise the production skin-write token, BLAS dependency predicate and packed-input lifetime.
Mock the direct queue and compare full vertex/index bytes, not just tokens. No DXR timings.
The native command-selection tests cover unknown/external producers and slot retirement.
"""
from pathlib import Path
import os
import shlex
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
s=(ROOT/"source/rendering/raytracing.cpp").read_text(encoding="utf-8-sig")
producer=(ROOT/"source/models/animationskinning.cpp").read_text(encoding="utf-8-sig")
gather=(ROOT/"source/rendering/raytracingscene.cpp").read_text(encoding="utf-8-sig")
def section(v,a,b):return v[v.index(a):v.index(b,v.index(a))]
gate=section(s,"    bool HasUnchangedSkinnedBlas(","    bool BuildBottomLevel(")
base=section(producer,"        if (skinBase)\n        {","            if (!m_Meshes[m].PreviousVertexValid)")
writer=section(base,"            if (m_Meshes[m].BaseVertexWriteVersion", "            D3D12_RESOURCE_BARRIER")
assert base.index("pCommandList->Dispatch(")<base.index(writer)<base.index("pCommandList->ResourceBarrier(")
assert producer.count("++m_Meshes[m].BaseVertexWriteVersion;")==1
assert "entry.SkinVertexWriteVersion = mesh.BaseVertexWriteVersion;" in gather
assert "std::is_same_v<std::decay_t<decltype(mesh)>, MeshData>" in gather
assert gather.count("entry.SkinVertexWriteVersion =")==1
assert s.count("level.SkinVertexWriteVersion = geometry.SkinVertexWriteVersion;")==2
assert "if (HasUnchangedSkinnedBlas(entry, bottom->second))" in s
assert "HasUnchangedSkinnedBlas(geometry, level))" in s
assert s.index("level.LastSeen = g_Serial;",s.index("bool BuildBottomLevel(")) < s.index("HasUnchangedSkinnedBlas(geometry, level))")
assert s.index("level.SkinVertexWriteVersion = 0;",s.index("bool BuildBottomLevel(")) < s.index("BuildCachedClusteredBottomLevel(commandList, *geometry.ClusterSource")
STUB=r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <map>
#include <random>
using UINT=unsigned;
using UINT64=uint64_t;
using Bytes=std::array<int,24>;
struct Resource {Bytes bytes{};};
struct Ref {Resource* p=nullptr;Resource* Get()const{return p;}explicit operator bool()const{return p!=nullptr;}};
struct RaytracingGeometry{
 bool Deforming=true,Skinned=true,ClusterSource=false;UINT64 SharedGeometryGeneration=0,SkinVertexWriteVersion=0;
 Ref Vertices,Indices;
};
struct BottomLevel{
 bool Result=false,Quantized=false;UINT64 SkinVertexWriteVersion=0;UINT UpdatesSinceBuild=0;Ref Vertices,Indices;
 Bytes vertexImage{},indexImage{};
};
struct FrameResources {BottomLevel level;struct Packed{UINT64 LastUsed;};std::map<Resource*,Packed>PackedSources;};
struct Settings {bool QuantizeBlasVertices=true;int DeformingBlasRebuildInterval=32;}g_Settings;
Resource* MakeVertexSourceKey(const RaytracingGeometry& e){return e.Vertices.p;}
UINT64 g_Serial=0;
struct Mesh {UINT64 BaseVertexWriteVersion=0;};
void write(Mesh* m_Meshes,unsigned m) {
@WRITER@
}
"""
TEST=r"""
struct Runs {UINT64 n=0,as=0,quant=0, skipped=0,failed=0;};
bool execute(FrameResources& frame,const RaytracingGeometry& e,Runs& w,bool fail=false){
    ++g_Serial;++w.n;auto& b=frame.level;
    if(HasUnchangedSkinnedBlas(e,b)){
        // The bytes consumed by DXR are exactly the already-built bytes from this slot.
        assert(b.vertexImage==e.Vertices.p->bytes && b.indexImage==e.Indices.p->bytes);
        const auto size=frame.PackedSources.size();KeepPackedSkinInput(frame,e,b);
        assert(frame.PackedSources.size()==size);
        auto it=frame.PackedSources.find(e.Vertices.p);
        if(b.Quantized && it!=frame.PackedSources.end())assert(it->second.LastUsed==g_Serial);
        ++w.skipped;return true;
    }
    b.SkinVertexWriteVersion=0;
    if(fail){++w.failed;return false;} // No reuse token recorded on a failed build.
    ++w.as;if(g_Settings.QuantizeBlasVertices){++w.quant;frame.PackedSources[e.Vertices.p]={g_Serial};}
    const int interval=g_Settings.DeformingBlasRebuildInterval;
    b.UpdatesSinceBuild=b.Result && b.Quantized==g_Settings.QuantizeBlasVertices &&
        (interval<=0||b.UpdatesSinceBuild<UINT(interval))?b.UpdatesSinceBuild+1:0;
    b.Result=true;b.Vertices=e.Vertices;b.Indices=e.Indices;
    b.vertexImage=e.Vertices.p->bytes;b.indexImage=e.Indices.p->bytes;
    b.Quantized=g_Settings.QuantizeBlasVertices;b.SkinVertexWriteVersion=e.SkinVertexWriteVersion;return false;
}
int main(){
 Resource vb[5]{},ib[5]{};Mesh producer[1];FrameResources slots[3]{};RaytracingGeometry e;
 e.Vertices.p=vb;e.Indices.p=ib; Runs paused{};
 for(int i=0;i<6;++i)assert(!execute(slots[i%3],e,paused)); // Unknown state before first write.
 write(producer,0);e.SkinVertexWriteVersion=producer[0].BaseVertexWriteVersion;
 for(int i=0;i<3;++i)assert(!execute(slots[i],e,paused));
 Runs rest{};
 for(int i=0;i<300;++i)assert(execute(slots[i%3],e,rest));
 assert(rest.as==0 && rest.quant==0);
 printf("Known paused pose after 3-slot warm-up: 300 -> %llu BLAS submissions, 300 -> %llu quantizations.\n",
    (unsigned long long)rest.as,(unsigned long long)rest.quant);
 Runs cadence{};for(int i=0;i<300;++i){if(i%10==0){++vb[0].bytes[0];write(producer,0);}
   e.SkinVertexWriteVersion=producer[0].BaseVertexWriteVersion;execute(slots[i%3],e,cadence);}
 assert(cadence.as==93 && cadence.quant==93); // 90 pose changes across three slots + three scheduled quality rebuilds.
 printf("One actual base write in ten frames: 300 -> %llu BLAS submissions and quantizations.\n",(unsigned long long)cadence.as);
 Runs mixed{};std::mt19937 rng(0x6f570b);
 for(unsigned i=0;i<32768;++i){
    auto& slot=slots[rng()%3];auto op=rng()%16;auto& b=slot.level;
    e.Skinned=true;e.Deforming=true;e.ClusterSource=false;e.SharedGeometryGeneration=0;
    if(op<=2){ // new bone/morph/cloth/skinning write; bytes change before the observed token
       ++e.Vertices.p->bytes[rng()%24];write(producer,0);
    }else if(op==3){e.Vertices.p=&vb[rng()%5];write(producer,0);}
    else if(op==4){e.Indices.p=&ib[rng()%5];} // Replaced index resource, even when descriptor version matches
    else if(op==5){e.Skinned=false; ++e.Vertices.p->bytes[1];write(producer,0);} // untracked source in fixture
    else if(op==6){e.SharedGeometryGeneration=1;}
    else if(op==7){e.ClusterSource=true;}
    else if(op==8){b.Result=false;}
    else if(op==9){g_Settings.QuantizeBlasVertices=!g_Settings.QuantizeBlasVertices;}
    else if(op==10){g_Settings.DeformingBlasRebuildInterval=rng()%5;}
    else if(op==11){slot.PackedSources.clear();} // low-memory eviction: no spurious reallocation
    // Else: advancing scene time/world/previous skin history/outline never writes the current base VB.
    e.SkinVertexWriteVersion=e.Skinned?producer[0].BaseVertexWriteVersion:0;
    if(op==12)e.SkinVertexWriteVersion=0; // missing producer information
    const bool MUST=!b.Result||!e.Skinned||!e.SkinVertexWriteVersion||e.ClusterSource||e.SharedGeometryGeneration||
      b.SkinVertexWriteVersion!=e.SkinVertexWriteVersion||b.Vertices.Get()!=e.Vertices.Get()||
      b.Indices.Get()!=e.Indices.Get()||b.Quantized!=g_Settings.QuantizeBlasVertices||
      (g_Settings.DeformingBlasRebuildInterval>0 && b.UpdatesSinceBuild>=UINT(g_Settings.DeformingBlasRebuildInterval));
    const bool fail=(rng()%19)==0;
    bool reused=execute(slot,e,mixed,fail);
    assert(reused==!MUST);if(!reused && fail)assert(b.SkinVertexWriteVersion==0);
 }
 // Equality after wrap cannot incorrectly revive an ancient token. Saturation becomes unknown.
 producer[0].BaseVertexWriteVersion=UINT64_MAX-1;write(producer,0);write(producer,0);
 e.SkinVertexWriteVersion=producer[0].BaseVertexWriteVersion;
 assert(e.SkinVertexWriteVersion==UINT64_MAX);
 slots[0].level.SkinVertexWriteVersion=UINT64_MAX;assert(!HasUnchangedSkinnedBlas(e,slots[0].level));
 printf("32768 mixed slot cases, %llu skips/%llu failed submissions; byte oracle, source/quality changes, "
        "staggered rebuild budget gate, zero and saturated versions passed.\n",
        (unsigned long long)mixed.skipped,(unsigned long long)mixed.failed);
}
"""
with tempfile.TemporaryDirectory() as d:
    cpp=Path(d)/"test.cpp";exe=Path(d)/"test";cpp.write_text(STUB.replace("@WRITER@",writer)+gate+TEST)
    subprocess.run([*shlex.split(os.environ.get("CXX","c++")),"-std=c++17","-O2",
                    *shlex.split(os.environ.get("CXXFLAGS","")),str(cpp),"-o",str(exe)],check=True)
    subprocess.run([str(exe)],check=True)
