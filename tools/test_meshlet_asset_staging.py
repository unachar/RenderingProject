"""Exercise production meshlet registration/prepare and StageRanges with a CPU copy recorder (no D3D)."""
import os
from pathlib import Path
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]


def test_meshlet_asset_staging():
    prod = (ROOT / "source/rendering/meshlets/meshletmanager.cpp").read_text(encoding="utf-8-sig")
    buffer = (ROOT / "source/rendering/gpuscene/gpuscenebuffer.cpp").read_text(encoding="utf-8-sig")
    asset = (ROOT / "source/rendering/meshlets/meshletbuilder.h").read_text(encoding="utf-8-sig")
    # Qualify the two MSVC-style type/field name collisions in the fixture, without changing layouts.
    asset = asset.replace("#pragma once", "").replace("Bounds Bounds;", "Meshlets::Bounds Bounds;")
    asset = asset.replace("vector<Bounds> Bounds;", "vector<Meshlets::Bounds> Bounds;")
    code = asset + r"""
#include <algorithm>
#include <cassert>
#include <cstring>
#include <functional>
#include <iostream>
#include <unordered_map>
#include <unordered_set>
using namespace std;
struct ID3D12GraphicsCommandList {}; struct ID3D12Device {};
constexpr int D3D12_RESOURCE_STATE_COPY_DEST = 1, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE = 2;
namespace GraphicsDevice {
    uint32_t frame;
    uint32_t GetFrameIndex(){return frame % 3;}
    ID3D12Device* GetDevice(){return nullptr;}
}
namespace GpuScene {
    struct Stats {uint32_t InstanceSlots, ActiveInstances;};
    struct Instance {uint32_t Flags, MeshIndex, LODGroupIndex;};
    vector<Instance> slots;
    Stats Statistics(){return {uint32_t(slots.size()), uint32_t(count_if(slots.begin(),slots.end(),
        [](auto& i){return i.Flags != 0;}))};}
    const Instance* GetInstance(uint32_t i){return &slots.at(i);}
}
namespace GPUVisibility { vector<uint32_t> LODMeshes(uint32_t){return {};} }
struct RenderGraph {
    struct ImportedResource {const char* Name; void* Resource; int InitialState,FinalState; bool HasFinalState;};
    struct PassBuilder {void Write(int,int){}};
    vector<function<void(ID3D12GraphicsCommandList*)>> passes;
    int ImportResource(ImportedResource){return 0;}
    template<class Setup,class Exec> void AddPass(const char*,Setup setup,Exec exec){
        PassBuilder b;setup(b);passes.emplace_back(exec);
    }
};
struct GpuSceneUploadRange {uint32_t First,Count;};
struct GpuSceneBuffer {
    int State=1;
    uint32_t m_Stride=0, capacity=0;
    bool m_NeedsFullUpload=true;
    array<bool,3> m_TrimIdleUpload{}; array<uint64_t,3> m_UploadBytes{};
    vector<uint8_t> resource, upload;
    struct Slice {uint64_t Destination,Source,Size;}; vector<Slice> m_Copies;
    uint64_t MemoryBytes()const{return resource.size();}
    void* Resource(){return this;}
    void BeginFrame(uint32_t){m_Copies.clear();}
    bool Ensure(ID3D12Device*,uint32_t count,uint32_t stride,uint32_t,const wchar_t*){
        if(capacity && count<=capacity)return false;
        capacity=max(1024u,capacity);
        while(capacity<count)capacity*=2;
        m_Stride=stride;resource.assign(size_t(capacity)*stride,0xcd);m_NeedsFullUpload=true;return true;
    }
    uint64_t StageRanges(ID3D12Device*,uint32_t,const void*,uint32_t,span<const GpuSceneUploadRange>);
    uint64_t StageCopies(ID3D12Device*,uint32_t,const void* data,uint64_t bytes){
        upload.resize(bytes);
        for(auto s:m_Copies)
            memcpy(upload.data()+s.Source,static_cast<const uint8_t*>(data)+s.Destination,s.Size);
        return bytes;
    }
    void Copy(ID3D12GraphicsCommandList*,uint32_t){
        for(auto s:m_Copies)memcpy(resource.data()+s.Destination,upload.data()+s.Source,s.Size);
        if(!m_Copies.empty())m_NeedsFullUpload=false;
    }
};
""" + buffer[buffer.index("uint64_t GpuSceneBuffer::StageRanges("):buffer.index("uint64_t GpuSceneBuffer::StageCopies(")]
    code += prod[prod.index("namespace MeshletManager\n"):prod.index("    void BuildImportedMesh(")]
    code += prod[prod.index("    void Register("):]
    code += r"""
using namespace MeshletManager;
using Vec = array<uint64_t,6>;
const Vec zero{};
Meshlets::Asset make(uint32_t n, uint32_t seed){
    Meshlets::Asset a;
    for(uint32_t i=0;i<n;i++){
        a.Meshlets.push_back({64*i,64,126*i,126});
        Meshlets::Bounds b{};b.Radius=float(seed+i);a.Bounds.push_back(b);
        for(uint32_t j=0;j<64;j++)a.Vertices.push_back(seed+i+j);
        for(uint32_t j=0;j<126;j++)a.Primitives.push_back(seed+7*i+j);
        if(i%32==0)a.Clusters.push_back({i,min(32u,n-i),{},b});
    }
    return a;
}
uint32_t meshCount=24;
void add(uint32_t id,uint32_t n){
    GpuScene::slots.push_back({1,id,0});Register(id,make(n,id*100),id*19);
}
auto buffers(){
    return array<GpuSceneBuffer*,6>{&MeshletBuffer(),&VertexBuffer(),&PrimitiveBuffer(),&BoundsBuffer(),
                                    &ClusterBuffer(),&RangeBuffer()};
}
auto values(){
    const auto& a=AssetData();
    return array<span<const byte>,6>{as_bytes(span(a.Meshlets)),as_bytes(span(a.Vertices)),
      as_bytes(span(a.Primitives)),as_bytes(span(a.Bounds)),as_bytes(span(a.Clusters)),as_bytes(span(Ranges()))};
}
Vec sizes(){Vec v{};auto data=values();for(size_t i=0;i<6;i++)v[i]=data[i].size();return v;}
Vec delta(Vec a,Vec b){for(size_t i=0;i<6;i++)a[i]-=b[i];return a;}
Vec prep(bool record=true){
    RenderGraph g;Prepare(g,meshCount);auto bufs=buffers();auto src=values();Vec offsets{};
    for(size_t i=0;i<6;i++){
        auto& dst=*bufs[i];assert(dst.m_Copies.size()<=1);
        offsets[i]=dst.upload.size();
        if(!dst.m_Copies.empty()){
            auto range=dst.m_Copies.front();
            assert(range.Source==0 && range.Size==dst.upload.size() && range.Destination+range.Size==src[i].size());
        }
    }
    if(record){
        for(auto& pass:g.passes)pass(nullptr);
        for(size_t i=0;i<6;i++)if(!src[i].empty())
            assert(memcmp(bufs[i]->resource.data(),src[i].data(),src[i].size())==0);
    }
    ++GraphicsDevice::frame;return offsets;
}
uint64_t sum(Vec v){uint64_t n=0;for(auto x:v)n+=x;return n;}
int main(){
    for(uint32_t i=0;i<10;i++)add(2*i,32); // Sparse mesh ids, preallocated range table.
    const auto first=prep(false);assert(first==sizes());assert(prep()==first);assert(prep()==zero);
    auto prev=sizes();add(3,32);
    const auto single=prep(false);auto expected=delta(sizes(),prev);expected[5]=sizes()[5];
    assert(single==expected && prep()==single && prep()==zero);
    const auto oldBytes=sum(sizes());uint64_t ids=0;
    for(size_t i=0;i<6;i++)ids+=sizes()[i]/buffers()[i]->m_Stride;
    cout<<"append full/tail bytes="<<oldBytes<<"/"<<sum(single)
        <<", old uint32 dirty ids="<<ids<<" ("<<4*ids<<" bytes), new heap dirty ids=0\n";
    Invalidate(4);expected=zero;expected[5]=sizes()[5];assert(prep(false)==expected && prep()==expected);
    assert(Ranges()[4].MeshletCount==0);
    RestoreForValidation(4);assert(prep()==sizes() && Ranges()[4].MeshletCount==32);
    Replace(4,make(32,999),123);assert(prep(false)==sizes());assert(prep()==sizes()); // same lengths, new content
    // Cross separate payload allocation thresholds; a replacement resource must always get its prefix.
    prev=sizes();auto before=buffers();Vec cap{};for(size_t i=0;i<6;i++)cap[i]=before[i]->capacity*before[i]->m_Stride;
    add(7,180);const auto grown=prep(false);expected=delta(sizes(),prev);
    for(size_t i=0;i<6;i++)if(sizes()[i]>cap[i] || i==5)expected[i]=sizes()[i];
    assert(grown==expected && prep()==grown);assert(prep()==zero);
    Invalidate(2);prev=sizes();prep(false);add(9,2);
    const auto combined=prep();expected=delta(sizes(),prev);expected[5]=sizes()[5];assert(combined==expected);
    GpuScene::slots.front().Flags=0;const auto smaller=prep();assert(smaller==sizes()); // prune/repack
    meshCount=1800;expected=zero;expected[5]=16*meshCount;assert(prep(false)==expected && prep()==expected);
    Shutdown();GpuScene::slots.clear();meshCount=0;assert(prep()==zero);
    add(1,1);assert(prep()==sizes());
    cout<<"PASS: six byte-identical destination streams; append, holes, prune, same-size rebuild, growth, "
          "metadata-only edits, abandoned graphs, reset\n";
}
"""
    with tempfile.TemporaryDirectory() as t:
        path = Path(t)
        (path / "test.cpp").write_text(code, encoding="utf-8")
        if os.name == "nt":
            command = ["cl", "/nologo", "/EHsc", "/utf-8", "/std:c++20", "test.cpp"]
        else:
            command = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2", "test.cpp", "-o", "test.exe"]
        subprocess.run(command, cwd=path, check=True, timeout=60)
        subprocess.run([path / "test.exe"], cwd=path, check=True, timeout=20)


if __name__ == "__main__":
    test_meshlet_asset_staging()
