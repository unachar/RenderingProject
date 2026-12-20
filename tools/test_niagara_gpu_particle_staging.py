"""Differentially exercise the CPU-side grouping, input packing and readback in UpdateGPU.
No D3D12 device is required. The middle (device submission) is replaced by a deterministic
readback pattern. Run directly with a C++20 compiler; set CXXFLAGS for sanitizers.
"""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def span(src, start, end):
    i = src.index(start)
    return src[i:src.index(end, i + len(start))]


def fixture():
    gpu = (ROOT / "source/effects/niagaragpu.cpp").read_text(encoding="utf-8-sig")
    model = (ROOT / "source/effects/niagara.h").read_text(encoding="utf-8-sig")
    step = gpu[gpu.index("    bool UpdateGPU("):gpu.index("    void ShutdownGPU()")]
    # Use production particle layouts, scratch declarations, grouping/packing + readback loops.
    return r"""
#undef NDEBUG
#include <algorithm>
#include <array>
#include <bit>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>
using std::size_t;
namespace DirectX {
struct XMFLOAT2 {float x,y;}; struct XMFLOAT3 {float x,y,z;}; struct XMFLOAT4 {float x,y,z,w;};
}
using namespace DirectX;
using U=std::array<float,4>;
struct Parameter { U Value; };
struct Module { U Value, Secondary; };
struct Emitter { uint64_t Id; std::vector<Module> Modules; };
struct System { std::vector<Parameter> Parameters; };
struct GPUEmitterUpdate {const Emitter* Source; std::vector<Parameter> Parameters;};
struct ID3D12PipelineState {};
""" + span(model, "    struct Particle\n", "    struct SpawnTriangle") + span(
        gpu, "        struct GPUReferenceParticle", "        struct GPUState") + r"""
struct GPUState {
    std::unordered_map<uint64_t, ID3D12PipelineState*> PipelinesByHash;
""" + span(gpu, "            std::vector<GPUDispatch> ScratchDispatches", "            HANDLE Event") + r"""
    const void* MappedReadback{};
};
U Values(const System&, const Module& m) { return m.Value; }
uint64_t HashEmitterShader(const System&, const Emitter& e) { return e.Id; }
std::string Shader(const System&, const Emitter&, std::string&) {return "shader";}
bool Pipeline(GPUState&, const std::string&, ID3D12PipelineState*& p, std::string&) {
    static ID3D12PipelineState handle; p=&handle; return true;
}
bool prepare(GPUState& gpu, const std::vector<GPUEmitterUpdate>& updates,
             const std::vector<Particle>& particles, std::string& diagnostic) {
""" + span(step, "        auto& dispatches", "        if (packed.empty())") + r"""
    return true;
}
bool readback(GPUState& gpu, std::vector<Particle>& particles, std::string& diagnostic) {
    [[maybe_unused]] const auto& packed = gpu.ScratchPacked;
    [[maybe_unused]] const auto& dispatches = gpu.ScratchDispatches;
""" + ("    const auto& indices = gpu.ScratchIndices;\n" if "auto& indices = gpu.ScratchIndices" in step else "") + step[
        step.index("        const auto* results"):step.rindex("        return true;")] + r"""
    return true;
}
template<class GPU> size_t redundantIndexCapacity(const GPU& gpu) {
    if constexpr (requires { gpu.ScratchIndices; }) return gpu.ScratchIndices.capacity();
    else return 0;
}
Particle input(size_t n, uint64_t emitter) {
    float t=float(n);
    Particle p; p.Id=(uint64_t(7)<<54)+n; p.EmitterId=emitter;
    p.Position={t, t+.25f, -t}; p.Velocity={t+.75f, -t, -0.f};
    p.Color={.5f,t+.5f,-t,-0.f}; p.InitialColor={-t,-0.f,t+.75f,.25f};
    p.Size=t+1; p.InitialSize=-t; p.Age=t+.125f; p.Lifetime=t+2;
    p.ImpactNormal={.5f,-0.f,t}; p.ImpactVelocity={-t,.5f,-1}; p.ImpactSpeed=.125f;
    p.Custom={t+.25f,-t}; return p;
}
GPUReferenceParticle referenceInput(const Particle& p) {
    return {{p.Position.x,p.Position.y,p.Position.z,p.Age},
            {p.Velocity.x,p.Velocity.y,p.Velocity.z,p.Lifetime},p.Color,
            {p.Size,p.InitialSize,float(p.Id%10000),std::bit_cast<float>(uint32_t(p.Id))},
            p.InitialColor,{},{},{p.Custom.x,p.Custom.y,0,0}};
}
void setOutput(Particle& p, const GPUReferenceParticle& g) {
    p.Position={g.PositionAge.x,g.PositionAge.y,g.PositionAge.z}; p.Age=g.PositionAge.w;
    p.Velocity={g.VelocityLifetime.x,g.VelocityLifetime.y,g.VelocityLifetime.z};
    p.Lifetime=g.VelocityLifetime.w; p.Color=g.Color; p.Size=g.SizeInitialSeed.x;
    p.ImpactNormal={g.Impact.x,g.Impact.y,g.Impact.z}; p.ImpactSpeed=g.Impact.w;
    p.ImpactVelocity={g.ImpactVelocity.x,g.ImpactVelocity.y,g.ImpactVelocity.z};
    p.Custom={g.Custom.x,g.Custom.y};
}
void identical(const Particle& a, const Particle& b) {
    const auto x=referenceInput(a), y=referenceInput(b);
    assert(!std::memcmp(&x,&y,sizeof(x)) && a.Id==b.Id && a.EmitterId==b.EmitterId);
    assert(!std::memcmp(&a.ImpactNormal,&b.ImpactNormal,sizeof(a.ImpactNormal)));
    assert(!std::memcmp(&a.ImpactVelocity,&b.ImpactVelocity,sizeof(a.ImpactVelocity)));
    assert(!std::memcmp(&a.ImpactSpeed,&b.ImpactSpeed,sizeof(a.ImpactSpeed)));
}
size_t tested=0, mapped=0;
size_t check(GPUState& gpu, const std::vector<uint64_t>& ids, const std::vector<uint64_t>& group,
             int fault, bool cold=false) {
    std::vector<Emitter> emitters;
    for (size_t i=0;i<group.size();++i) {
        emitters.push_back({group[i],{}});
        if(i%3==0) emitters.back().Modules.push_back({{2,3,4,float(i)},{1,-0.f,-5,8}});
    }
    std::vector<GPUEmitterUpdate> updates;
    for (auto& emitter:emitters) {
        updates.push_back({&emitter,{}});
        if(updates.size()%2==0) updates.back().Parameters.push_back({{float(updates.size()),3,5,7}});
    }
    std::vector<Particle> particles;
    for (size_t i=0;i<ids.size();++i) particles.push_back(input(i,ids[i]));
    auto expected=particles;
    std::vector<size_t> flat;
    std::vector<U> uniforms;
    std::string diag;
    assert(prepare(gpu,updates,particles,diag));
    for (size_t g=0;g<group.size();++g) {
        size_t first=flat.size();
        std::vector<size_t> chosen;
        for(size_t i=0;i<ids.size();++i)
            if(std::find(group.begin(),group.end(),ids[i])==group.begin()+g) {
                flat.push_back(i); chosen.push_back(i);
            }
        const auto& d=gpu.ScratchDispatches[g];
        assert(d.Indices==chosen);
        if(chosen.empty()) { assert(!d.Pipeline && !d.First && !d.UniformOffset); continue; }
        assert(d.First==first && d.UniformOffset==uniforms.size()*sizeof(U) && d.Pipeline);
        size_t start=uniforms.size();
        for(const auto& p:updates[g].Parameters) uniforms.push_back(p.Value);
        for(const auto& m:emitters[g].Modules) { uniforms.push_back(m.Value); uniforms.push_back(m.Secondary); }
        if(start==uniforms.size()) uniforms.emplace_back();
    }
    assert(gpu.ScratchUniforms==uniforms && gpu.ScratchPacked.size()==flat.size());
    std::vector<GPUReferenceParticle> results;
    for (size_t s=0;s<flat.size();++s) {
        auto p=referenceInput(particles[flat[s]]);
        assert(!std::memcmp(&p,&gpu.ScratchPacked[s],sizeof(p)));
        // Every output lane identifies its packed slot, not its original particle index.
        std::array<float,32> lanes;
        for(size_t k=0;k<lanes.size();++k) lanes[k]=float(32*s+k+1);
        results.push_back(std::bit_cast<GPUReferenceParticle>(lanes));
    }
    size_t stop=results.size();
    if(!results.empty() && fault>=0) {
        stop=size_t(fault)%results.size();
        if(fault&1) results[stop].Color.w=std::numeric_limits<float>::quiet_NaN();
        else results[stop].PositionAge.x=std::numeric_limits<float>::infinity();
    }
    for(size_t s=0;s<results.size() && s<=stop;++s) setOutput(expected[flat[s]],results[s]);
    gpu.MappedReadback=results.data();
    bool ok=readback(gpu,particles,diag);
    assert(ok==(stop==results.size()));
    assert(diag==(ok?"":"Niagara GPU produced non-finite particle data; playback stopped."));
    for(size_t i=0;i<ids.size();++i) identical(particles[i],expected[i]);
    ++tested; mapped+=flat.size();
    if(cold) {
        const auto capacity=gpu.ScratchPacked.capacity(), index=redundantIndexCapacity(gpu);
        std::printf("mixed particles=%zu GPU=%zu packed capacity=%zu bytes duplicate indices=%zu bytes\n",
            ids.size(),flat.size(),capacity*sizeof(GPUReferenceParticle),index*sizeof(size_t));
        std::fflush(stdout);
        // Test the request, not a particular allocator's growth ratio, for 64K:16 sparse selection.
        assert(flat.size()==16 && capacity < ids.size()/2 && index==0);
    }
    return flat.size();
}
int main(){
    GPUState warm;
    std::mt19937 rng(421);
    for(size_t t=0;t<260;++t) {
        size_t n=1+t%16, count=(t%11==0)?1:1+rng()%1450;
        std::vector<uint64_t> group, ids;
        for(size_t i=0;i<n;++i) group.push_back((uint64_t(i+1)<<35)|17);
        std::shuffle(group.begin(),group.end(),rng);
        if(n>1 && t%9==0) group.back()=group.front(); // first update owns duplicates
        for(size_t i=0;i<count;++i) {
            auto slot=(t%5==0?i/29:t%5==1?i:rng())%(n+2);
            ids.push_back(slot<n?group[slot]:7);
        }
        check(warm,ids,group,(t%3==0)?int(t):-1);
    }
    // A sparse mix may gain one GPU particle per frame while total live count stays flat.
    GPUState growing;
    std::vector<uint64_t> mixed(1024,7);
    size_t allocations=0, last=0;
    for(size_t n=0;n<256;++n) {
        mixed[n]=42;
        check(growing,mixed,{42},-1);
        const size_t current=growing.ScratchPacked.capacity();
        allocations+=current!=last; last=current;
    }
    std::printf("packed capacity growths in 256 ramp frames: %zu\n",allocations);
    assert(allocations<=20);
    GPUState dense;
    std::vector<uint64_t> interleaved(65536,21);
    for(size_t i=1;i<interleaved.size();i+=2) interleaved[i]=32;
    assert(check(dense,interleaved,{32,21},-1)==65536 && !redundantIndexCapacity(dense));
    GPUState cold;
    std::vector<uint64_t> ids(65536,7);
    for(size_t i=0;i<16;++i) ids[i*4013]=(i%2)?32:21;
    check(cold,ids,{21,42,32},-1,true);
    std::printf("%zu cases, %zu packed inputs and dispatch-ordered destinations checked\n",tested,mapped);
}
"""


def test_niagara_gpu_particle_staging():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        (root / "stage.cpp").write_text(fixture(), encoding="utf-8")
        if os.name == "nt":
            cmd = ["cl", "/nologo", "/EHsc", "/std:c++20", "/O2", "stage.cpp", "/Fe:stage.exe"]
        else:
            cmd = [os.environ.get("CXX", "c++"), "-std=c++20", "-O2",
                   *shlex.split(os.environ.get("CXXFLAGS", "")), "stage.cpp", "-o", "stage.exe"]
        subprocess.run(cmd, cwd=root, check=True)
        subprocess.run([str(root / "stage.exe")], cwd=root, check=True)


if __name__ == "__main__":
    test_niagara_gpu_particle_staging()
