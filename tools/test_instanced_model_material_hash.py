"""Compare main-pass model submesh loops against uncached material hashing (portable C++20)."""
import os
from pathlib import Path
import re
import shlex
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1] / "source"
def read(path):
    return (root / path).read_text(encoding="utf-8-sig")
def between(s, start, end):
    a = s.index(start)
    return s[a:s.index(end, a)]
def func(s, start):
    a = s.index(start)
    return s[a:s.index("\n}", a)+2]

ins = read("systems/instancingsystem.cpp")
mat = read("rendering/materialbindings.cpp")
comp = read("ecs/componentmanager.h")
matsys = read("systems/materialsystem.cpp")
# A newly introduced path-dependent binding is not implicitly safe to memoize.
builder = between(mat, "    PBRConstants BuildPBRConstantsFromMaterial", "\n    // BindAssetSlot")
policy = between(ins, "    struct ModelBatchMaterialHash", "} // namespace")
assert set(re.findall(r"(?:ResolveHeapOffset|AcquireShadowRampSlot)\(material\.(\w+)\)", builder)) == set(
    re.findall(r"Material->(\w+)\.empty\(\)", policy))

src = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <random>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>
using namespace std;
using AssetHandle=uint64_t;using EntityID=unsigned;using UINT=unsigned;using UINT8=uint8_t;
using D3D12_GPU_VIRTUAL_ADDRESS=uint64_t;
struct XMFLOAT3 {float x{},y{},z{}; bool operator==(const XMFLOAT3&)const=default;};
struct XMFLOAT4 {float x{},y{},z{},w{};};struct XMUINT4 {uint32_t x{},y{},z{},w{};};
constexpr unsigned GpuSceneMaterialParameterVectors=256;
namespace FrameConstants {constexpr int g_kTEXTURE_SRV_START_INDEX=128;}
namespace RendererState {constexpr int g_kPBR_CB_ALIGNED_SIZE=4096;}
namespace ProcStudio {using Float4=XMFLOAT4;
""" + between(read("procedural/proceduraltextureparams.h"), "    struct TextureGpuParams", "    inline TextureGpuParams") + "}\n"
src += between(read("assets/materialasset.h"), "enum class MaterialSurface", "enum class MaterialTextureSlot")
src += between(comp, "enum class MaterialMode", "struct PostProcessComponent").replace(
    "ShaderClass ShaderClass", "::ShaderClass ShaderClass")
src += r"""
bool noise; unsigned long long calls, bytes, descriptorVisits, rampVisits, revisionVisits;
namespace NoiseCacheBindings {void Request(){noise=true;}}
namespace LiveToonTextures {unsigned ResolveHeapOffset(const string& s){
    return s.empty()?UINT32_MAX:(++descriptorVisits%5==1?UINT32_MAX:23);
}}
namespace LiveToonStyle {unsigned AcquireShadowRampSlot(const string& s){
    return s.empty()?0u:(unsigned(++rampVisits)/3)%7;
}}
namespace MaterialManager {
struct Runtime {struct {float DisplacementScroll[2]{},DisplacementScale{};} Editing;
    bool GraphUsesTime{},LiveDisplacement{},LiveBakedSurface{}; int DisplacementTextureDescriptor=-1;
    uint64_t Revision=0;};
const Runtime* FindRuntime(AssetHandle h){static Runtime r; if(!h)return nullptr;
    r.Revision=++revisionVisits; return &r;}
}
namespace MaterialSystem {bool IsTransparentMaterial(const MaterialComponent&);MaterialShadowMode ResolveShadowMode(const MaterialComponent&);}
namespace MaterialBindings {uint64_t GetMaterialBatchHash(const MaterialComponent&);}
"""
src += func(matsys, "bool MaterialSystem::IsTransparentMaterial") + func(matsys, "MaterialShadowMode MaterialSystem::ResolveShadowMode")
src += between(mat, "    uint64_t HashGeometry(", "\n    // BindAssetSlot").replace(
    "const auto* bytes =", "::bytes += size; const auto* bytes =")
src += func(mat, "uint64_t MaterialBindings::GetMaterialBatchHash").replace(
    "    if (material.RuntimeHandle", "    ++calls; if (material.RuntimeHandle", 1)
src += between(ins, "    struct ModelBatchMaterialHash", "} // namespace")
src += r"""
struct ID3D12PipelineState {};
struct View {uint64_t BufferLocation=0;unsigned SizeInBytes=0,Format=0;bool operator==(const View&)const=default;};
using D3D12_VERTEX_BUFFER_VIEW=View;using D3D12_INDEX_BUFFER_VIEW=View;
struct MeshData {
    bool VertexBuffer=true,IndexBuffer=true; View VertexBufferView{},IndexBufferView{};
    static constexpr unsigned LodCount=3; unsigned VertexCount=13,IndexCount=6,LodIndexCounts[2]{};
    int TextureIndex=-1;
    View GetLodIndexBufferView(unsigned i)const{return {IndexBufferView.BufferLocation+i,4*i,2};}
    unsigned GetLodIndexCount(unsigned i)const{return LodIndexCounts[i-1];}
};
using StaticMeshData=MeshData;
struct ProceduralInstanceSet { vector<int> Transforms; }; // batches without entities are outside this test
struct AnimationModelResource { vector<MeshData> Meshes;
    unsigned GetMeshCount() const{return unsigned(Meshes.size());}
    const MeshData& GetMeshData(unsigned i)const{return Meshes.at(i);}
    XMFLOAT3 GetAabbCenter()const{return {1,2,3};} XMFLOAT3 GetAabbExtents()const{return {5,6,7};}
};
struct StaticModelResource : AnimationModelResource {};
struct InstancingComponent {unsigned GroupId=0;};
namespace ComponentManager {template<class T>bool HasComponent(unsigned e){return e%5!=0;}
    template<class T>T& GetComponentUnchecked(unsigned e){static T t;t.GroupId=e%3;return t;}}
struct AnimationModelComponent {int ModelId=1;string CurrentAnimation="walk",NextAnimation="run";
    float CurrentTime=0,NextTime=0,BlendRate=0;struct Layer{string AnimationName;float CurrentTime;};
    vector<Layer> ActiveAnimationLayers{{"idle",.25f},{"look",.75f}};};
struct ShaderDescription { const char *vsPath,*psPath;bool isModel,enableAlphaBlend; };
namespace PsoManager {unsigned psoCalls=0,failEvery=0; ID3D12PipelineState pso[2];
    ID3D12PipelineState* GetOrCreateGraphicsPso(const ShaderDescription& s){++psoCalls;
        return failEvery && psoCalls%failEvery==0?nullptr:&pso[s.enableAlphaBlend];}}
struct {bool transparentPass;} ctx;
"""
src += between(ins, "enum class InstanceKind", "static const MaterialComponent& DefaultMaterial()")
src += "const char* ResolvePixelShader(EntityID, InstanceKind){return \"frag\";}\n"
src += func(ins, "BatchKey InstancingSystem::MakeKey").replace("InstancingSystem::", "")
# Compare every field of the first prototype (including material/model and LOD resources)
# and the ordered membership of each batch, not just the set of generated hashes.
src = src.replace("    InstanceKind Kind =", "    bool operator==(const InstanceBatch&)const=default;\n    InstanceKind Kind =", 1)
src += between(ins, "struct BatchBuilder\n", "bool InstancingSystem::SetupDrawContext")
model_loops = ins[ins.index("void InstancingSystem::BuildMainBatches"):]
for name, mod in (("Animated", "AnimationModelResource"), ("Static", "StaticModelResource")):
    a = model_loops.index("        ModelBatchMaterialHash materialHash")
    b = model_loops.index("\n    }\n", a)
    body = model_loops[a:b]
    assert body.count("materialHash.Get()") == 1 and body.index("if (!pso)") < body.index("materialHash.Get()")
    model_loops = model_loops[b:]
    src += f"""template<bool Cached> void add{name}(BatchBuilder& b, EntityID entity, {mod}* model,
                const MaterialComponent* material,const AnimationModelComponent& animation) {{
        int entityTexture=14, normal=15;
        auto addEntity=[&](EntityID e,const InstanceBatch& proto,const BatchKey& k){{b.Add(e,proto,k);}};
    """ + body.replace("materialHash.Get()", "(Cached ? materialHash.Get() : material ? MaterialBindings::GetMaterialBatchHash(*material) : 0)") + "\n}\n"
src += r"""
struct Stats {uint64_t calls,bytes,descriptors,ramps,revisions; unsigned psos; bool noise;};
template<bool cached>
Stats pack(BatchBuilder& b,MaterialComponent* mat,unsigned entities,AnimationModelResource& a,StaticModelResource& s) {
    b.Reset();noise=false;calls=bytes=descriptorVisits=rampVisits=revisionVisits=0;PsoManager::psoCalls=0;
    AnimationModelComponent anim;
    for(unsigned e=0;e<entities;++e) {
        anim.BlendRate=float(e%3)*.25f;
        if(e%2)addStatic<cached>(b,e,&s,mat,anim);else addAnimated<cached>(b,e,&a,mat,anim);
    }
    return {calls,bytes,descriptorVisits,rampVisits,revisionVisits,PsoManager::psoCalls,noise};
}
int main(int argc,char**){
    mt19937 rng(20122026); BatchBuilder ref,actual;AnimationModelResource a;StaticModelResource s;
    MaterialComponent m; uint64_t items=0;
    auto run=[&](MaterialComponent* mat,unsigned entities){
        auto before=pack<false>(ref,mat,entities,a,s);auto after=pack<true>(actual,mat,entities,a,s);
        assert(ref.lookup==actual.lookup && ref.batches==actual.batches);
        assert(tie(before.descriptors,before.ramps,before.revisions,before.psos,before.noise)==
               tie(after.descriptors,after.ramps,after.revisions,after.psos,after.noise));
        for(auto& batch:actual.batches)items+=batch.Entities.size();
        return pair{before,after};
    };
    string MaterialComponent::*paths[]={&MaterialComponent::LiveToonDefPath,&MaterialComponent::LiveToonFacePath,
        &MaterialComponent::LiveToonTextureRampPath,&MaterialComponent::LiveToonLayerPath,
        &MaterialComponent::LiveToonShadeColorPath,&MaterialComponent::LiveToonShadowRampPath};
    for(unsigned i=0;i<384;++i){
        m={}; m.PartParams[i%15].NormalBias=(rng()%369)*.01f;m.Roughness=float(i%16)/16;
        m.Noise[0].Width=i%2;m.LiveSurfaceOverride=i%5==0;m.BaseColor.w=.75f;m.ShadingModel=i%8;
        m.GraphProgramID=int(i%512); if(i%11<6)m.*paths[i%11]="changing";
        if(i%17==0)m.RuntimeHandle=4;
        PsoManager::failEvery=i%13;ctx.transparentPass=i%2;
        for(auto* model:{&a,static_cast<AnimationModelResource*>(&s)}){
            model->Meshes.assign(i%24,{});
            for(auto& mesh:model->Meshes){
                mesh.VertexBufferView={rng()%12,123,4};mesh.IndexBufferView={rng()%17,66,7};
                mesh.IndexCount=rng()%13;mesh.LodIndexCounts[0]=rng()%3;mesh.LodIndexCounts[1]=rng()%4;
                mesh.VertexBuffer=rng()%13!=0;mesh.IndexBuffer=rng()%11!=0;mesh.TextureIndex=int(rng()%4)-1;
            }
        }
        auto [u,c]=run(i%19==0?nullptr:&m,i%21);
        if(i%11<6||m.RuntimeHandle)assert(c.calls==u.calls);else assert(c.calls<=i%21);
    }
    a.Meshes.assign(16,{});for(auto& g:a.Meshes){g.VertexBufferView={9,32,1};g.IndexBufferView={11,64,2};}
    s.Meshes=a.Meshes;m={};m.Noise[0].Width=42; PsoManager::failEvery=0;
    auto [u,c]=run(&m,256);assert(u.calls==4096 && c.calls==256 && u.noise && c.noise);
    printf("PASS: 385 batch preparations, %llu ordered memberships; full material hashes %llu -> %llu, hash bytes %llu -> %llu\n",
        (unsigned long long)items,(unsigned long long)u.calls,(unsigned long long)c.calls,
        (unsigned long long)u.bytes,(unsigned long long)c.bytes);
    if(argc>1){
        array<double,21> old{},now{};
        auto timed=[&]<bool Cached>(){
            auto start=chrono::steady_clock::now();
            auto stats=pack<Cached>(actual,&m,256,a,s);
            assert(stats.psos==4096 && !actual.batches.empty());
            return chrono::duration<double,micro>(chrono::steady_clock::now()-start).count();
        };
        for(unsigned i=0;i<old.size();++i){
            if(i%2==0){old[i]=timed.operator()<false>();now[i]=timed.operator()<true>();}
            else{now[i]=timed.operator()<true>();old[i]=timed.operator()<false>();}
        }
        sort(old.begin(),old.end());sort(now.begin(),now.end());
        printf("Portable CPU submesh packing median (21 alternating pairs): %.1f -> %.1f us\n",old[10],now[10]);
    }
}
"""
with tempfile.TemporaryDirectory() as d:
    p = Path(d)
    (p / "test.cpp").write_text(src, encoding="utf-8")
    subprocess.run([os.getenv("CXX","c++"), "-std=c++20", *shlex.split(os.getenv("CXXFLAGS","-O2")),
                    str(p / "test.cpp"), "-o", str(p / "test")], check=True)
    subprocess.run([str(p / "test"), *sys.argv[1:]], check=True)
