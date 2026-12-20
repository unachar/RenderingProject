"""Exercise the production triangle-ID producer/consumer guards without a D3D12 device.

Only COM capability/compile/PSO success and dispatch bodies are stand-ins.
test_visibility_payload_reuse.py separately compiles the actual shaders.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
G = (ROOT / "source/rendering/gpudriven/gpudrivenrenderer.cpp").read_text(encoding="utf-8-sig")
V = (ROOT / "source/rendering/visibilitybuffer.cpp").read_text(encoding="utf-8-sig")


def section(src, start, end):
    i = src.index(start)
    return src[i:src.index(end, i)]


# Actual compile calls (and their short-circuit order), frame eligibility,
# resolver preflight, and fallback selection. Unavailable PSOs must not leave
# triangle IDs in an image subsequently decoded as packed materials.
build = section(G, "D3D12_FEATURE_DATA_SHADER_MODEL resolveModel", "                auto p = pipeline;")
prepare = section(G, "if (RendererSettings::GetComputeGBufferEnabled() &&", "    auto* device =")
resolve = section(G[G.index("bool GPUDrivenRenderer::ResolveVisibility("):],
                  "auto& data = Data();", "ScopedGeometryRead geometryRead")
generate = section(V[V.index("void VisibilityBuffer::GenerateGBuffer("):],
                   "if (!commandList", "ID3D12DescriptorHeap* heaps")
assert "state.Active = false;" in section(G, "void GPUDrivenRenderer::Prepare(", prepare)
assert "state.Active = true;" in G[G.index(prepare):G.index("void GPUDrivenRenderer::Draw(")]
assert "SetPipelineState(g_VisibilityPso.Get())" in V[V.index(generate):]

source = r"""
#include <cassert>
#include <cstdio>
#include <string_view>
constexpr int D3D12_FEATURE_SHADER_MODEL = 1, D3D_SHADER_MODEL_6_6 = 0x66;
struct D3D12_FEATURE_DATA_SHADER_MODEL { int HighestShaderModel; };
struct Device {
    int hr, model;
    int CheckFeatureSupport(int kind,D3D12_FEATURE_DATA_SHADER_MODEL* q,size_t n) {
        assert(kind==D3D12_FEATURE_SHADER_MODEL && n==sizeof(*q) && q->HighestShaderModel==0x66);
        if(hr>=0) q->HighestShaderModel=model; // On failure the requested 6.6 value can remain.
        return hr;
    }
};
bool SUCCEEDED(int hr) { return hr>=0; }
struct State { bool Active, VisibilityPSO, VisibilityResolvePSO, IndexedVelocityPSO; } state;
State& Data() { return state; }
namespace RendererSettings { bool GetComputeGBufferEnabled() { return true; } }
int calls, failures;
bool compile(std::wstring_view file,std::string_view target,int&){
    const char* targets[]={"vs_6_5","ps_6_5","cs_6_6"};
    const wchar_t* files[]={L"GPUDrivenOpaqueVS.hlsl",L"GPUDrivenVisibilityPS.hlsl",L"GPUDrivenVisibilityResolveCS.hlsl"};
    assert(calls<3 && file.ends_with(files[calls]) && target==targets[calls]);
    return !(failures & (1<<calls++));
}
bool Build(Device* device){int visibilityVS{},ps{},cs{};
""" + build + "return true; } return false; }\nvoid Prepare(){\n" + prepare + r"""
    state.Active=true;
}
namespace GPUDrivenRenderer {
bool ResolveVisibility(bool commands,int,int,unsigned width,unsigned height){
""" + resolve + r"""
    return true;
}}
bool packedAvailable, packed;
bool IsAvailable(){return packedAvailable;}
void Generate(bool commandList,int visibilitySrv,int depthSrv,unsigned width,unsigned height){
""" + generate + r"""
    packed=true;
}
int main(){
    int cases=0;
    for(int hr : {-1,0}) for(int model : {0x60,0x65,0x66})
    for(failures=0;failures<8;failures++) {
        Device d{hr,model}; calls=0;
        bool pair=Build(&d), supported=hr>=0 && model>=0x66;
        assert(pair==(supported && !failures));
        assert(calls==(!supported?0:failures&1?1:failures&2?2:3));
        for(int psos=0;psos<8;psos++) for(bool available : {false,true}) {
            state={false,pair && bool(psos&1),pair && bool(psos&2),bool(psos&4)};
            Prepare();
            assert(state.Active==(pair && psos==7));
            packedAvailable=available; packed=false;
            Generate(true,0,0,1023,737);
            assert(packed==(!state.Active && available));
            ++cases;
        }
    }
    std::printf("%d capability, shader/PSO failure and packed-fallback combinations passed\n",cases);
}
"""

if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as tmp:
        wd = Path(tmp)
        (wd / "test.cpp").write_text(source, encoding="utf-8")
        subprocess.run([os.getenv("CXX", "c++"), "-std=c++20", "-Werror", "-Wall", "-Wextra",
                        "test.cpp", "-o", "test"], cwd=wd, check=True)
        subprocess.run([wd / "test"], check=True)
