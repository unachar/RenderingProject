"""MSVC x64 developer prompt: python tools/scene_detail_pipeline_test.py."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
gpu = (root / 'source/rendering/gpudriven/gpudrivenrenderer.cpp').read_text(encoding='utf-8-sig')
imp = (root / 'source/rendering/impostorrenderer.h').read_text(encoding='utf-8-sig')

# Extract both production preflights, substituting counters at their first
# GPU calls. A released scene can have thousands of slots but no live geometry.
gpu_start = gpu.index('    auto& data = Data();', gpu.index('bool GPUDrivenRenderer::ResolveDisplayMaterialDetail'))
imp_start = imp.index('        if (!s.Config.Enabled', imp.index('static void BeginPass('))
source = r"""
#include <cstdio>
#include <vector>
#include <cassert>
#include <algorithm>
struct LODComponent {};
struct StaticModelComponent {};
struct World {
    static inline std::vector<unsigned> models;
    template <class... T> static const auto& GetView() { return models; }
};
struct RendererSettings { static bool IsGeometryDebugActive() { return false; } };
struct { struct { bool Enabled=true; } Config; bool BakeFailed=false; } s;
bool WantPass() {
""" + imp[imp_start:imp.index('        const uint32_t passBit', imp_start)].replace('return;', 'return false;') + r"""
    return true;
}
struct GpuScene {
    unsigned ActiveInstances=0, InstanceSlots=5000;
    static GpuScene& Statistics() { static GpuScene scene; return scene; }
};
struct State { bool Active=true, VisibilityResolvedThisFrame=false; };
State& Data(){ static State state; return state; }
struct Inputs {
    int Strength=1, Output=1, TsrHistory=1, TsrDetailHistory=1, TsrPreviousHistory=1,
        InternalBaseColor=1, InternalEmission=1, InternalNormal=1, InternalMaterial=1,
        SceneLighting=1, InternalDisplayColor=1;
};
bool WantDetail(bool commands, const Inputs& inputs) {
""" + gpu[gpu_start:gpu.index('    const auto outputDesc',gpu_start)] + r"""
    return true;
}
int main() {
    unsigned errors=0;
    for (unsigned active : {0u,1u,5000u})
    for (bool visibility : {false,true})
    for (bool gpuActive : {false,true})
    for (bool enabled : {false,true})
    for (bool hasInput : {false,true}) {
        GpuScene::Statistics().ActiveInstances=active;
        Data().Active=gpuActive;
        Data().VisibilityResolvedThisFrame=visibility;
        Inputs in;
        in.Strength=enabled;
        in.TsrHistory=hasInput;
        bool want=WantDetail(true,in);
        errors+=want!=(active!=0 && enabled && gpuActive && hasInput);
        errors+=Data().VisibilityResolvedThisFrame;
    }
    errors+=WantPass();
    World::models.push_back(5);
    errors+=!WantPass();
    s.Config.Enabled=false;
    errors+=WantPass();
    printf("48 preflight scenarios + 3 impostor checks: %u errors\n",errors);
    return errors?1:0;
}
"""
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    (folder/'test.cpp').write_text(source, encoding='utf-8')
    subprocess.run(['cl','/nologo','/utf-8','/std:c++20','/EHsc','/O2','test.cpp'], cwd=folder, check=True)
    subprocess.run([folder/'test.exe'],cwd=folder,check=True)

# Hold the driver/compiler worker behind a gate. Execute the actual polling and
# publication logic, with lightweight stand-ins for COM objects, not a GPU.
start = gpu.index('    bool EnsureDisplayDetailPipeline(')
end = gpu.index('\n    }', start) + len('\n    }')
job = r"""
#include <future>
#include <atomic>
#include <cassert>
#include <cstdio>
#include <thread>
#include <chrono>
using namespace std::chrono_literals;
struct Handle {
    int* value = nullptr;
    int* Get() const { return value; }
    Handle& operator=(int* p) { value = p; return *this; }
    operator int*() const { return value; }
};
int gpuDevice = 1, rootId = 2, nextId = 3;
struct GraphicsDevice {
    static int* GetDevice() { return &gpuDevice; }
    static int GetFeatureCapabilities() { return 42; }
};
void WriteGraphicsLog(const char*, ...) {}
struct DisplayDetailBuild {
    Handle Device, OpaqueRoot;
    bool Raster = false;
    int* Main = nullptr;
    int* Mask = nullptr;
    int* ComputeMask = nullptr;
};
struct State {
    bool DisplayDetailCompileAttempted=false, DisplayDetailRasterCompileAttempted=false;
    int* DisplayDetailPSO=nullptr;
    int* DisplayDetailRasterPSO=nullptr;
    int* DisplayDetailMaskPSO=nullptr;
    int* DisplayDetailMaskComputePSO=nullptr;
    Handle OpaqueRoot{&rootId};
    bool VisibilityPSO=true, Signature=true;
    std::future<DisplayDetailBuild> PendingDisplayDetail;
};
bool SupportsDisplayDetailLoads(int*) { return true; }
std::atomic<int> jobs{0};
std::promise<void> gate;
auto waitGate=gate.get_future().share();
auto ui=std::this_thread::get_id();
unsigned factories=0, mode=0;
void InstallDisplayDetailRasterFactory(State&) {
    assert(std::this_thread::get_id()==ui);
    ++factories;
}
DisplayDetailBuild BuildDisplayDetail(DisplayDetailBuild build, int caps) {
    assert(std::this_thread::get_id()!=ui && caps==42);
    ++jobs;
    assert(waitGate.wait_for(5s)==std::future_status::ready);
    if(mode==1) throw 1;
    if(mode==2) return build;
    build.Main=build.Raster?&nextId:&rootId;
    if(build.Raster && mode!=3) build.Mask=&gpuDevice;
    return build;
}
""" + gpu[start:end] + r"""
int main(){
    State state;
    assert(!EnsureDisplayDetailPipeline(state,false));
    assert(state.PendingDisplayDetail.valid());
    const auto a=std::chrono::steady_clock::now();
    for (int k=0;k<1000;++k) assert(!EnsureDisplayDetailPipeline(state,k%2));
    const auto b=std::chrono::steady_clock::now();
    assert(!state.DisplayDetailPSO && !state.DisplayDetailRasterCompileAttempted);
    gate.set_value();
    state.PendingDisplayDetail.wait();
    assert(!EnsureDisplayDetailPipeline(state,true)); // publish visibility, queue raster
    assert(EnsureDisplayDetailPipeline(state,false));
    state.PendingDisplayDetail.wait();
    assert(EnsureDisplayDetailPipeline(state,true));
    assert(factories==1 && jobs==2 && state.DisplayDetailPSO==&rootId && state.DisplayDetailRasterPSO==&nextId);
    State stale;
    assert(!EnsureDisplayDetailPipeline(stale,false));
    stale.PendingDisplayDetail.wait();
    stale.OpaqueRoot=&nextId;
    assert(!EnsureDisplayDetailPipeline(stale,false)); // requeue instead of publishing stale
    assert(!stale.DisplayDetailPSO);
    stale.PendingDisplayDetail.wait();
    assert(EnsureDisplayDetailPipeline(stale,false));
    assert(jobs==4);
    for(mode=1;mode<=3;++mode) {
        State failed;
        assert(!EnsureDisplayDetailPipeline(failed,true));
        failed.PendingDisplayDetail.wait();
        for(int k=0;k<100;++k) assert(!EnsureDisplayDetailPipeline(failed,true));
        assert(!failed.PendingDisplayDetail.valid() && !failed.DisplayDetailRasterPSO);
        assert(!EnsureDisplayDetailPipeline(failed,false)); // independent fallback mode still usable
        failed.PendingDisplayDetail.wait();
    }
    assert(jobs==10 && factories==1);
    printf("PASS: 1000 blocked-compiler polls in %.3f ms, variant changes, stale layout, exception and failure guards\n",
           std::chrono::duration<double,std::milli>(b-a).count());
}
"""
with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    (folder/'job.cpp').write_text(job, encoding='utf-8')
    subprocess.run(['cl','/nologo','/utf-8','/std:c++20','/EHsc','/O2','job.cpp'], cwd=folder, check=True)
    subprocess.run([folder/'job.exe'],cwd=folder,check=True,timeout=15)
