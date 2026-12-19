"""Exercise the actual ScenePasses hook with stand-ins, without a Windows SDK."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
PRELUDE = r'''
#include "rendering/field/fieldpreviewdepth.h"
#include "rendering/field/fieldpreviewdrawd3d12.h"
#include <array>
#include <cassert>
#include <cstring>
#include <memory>

namespace FieldDraw=UnifiedField::FieldPreviewDrawD3D12;
namespace FieldDepth=UnifiedField::FieldPreviewDepth;
namespace FieldPreview {
    struct Sphere {float x,y,z,radius; UINT material;};
    struct Owner {
        inline static unsigned initializations=0,draws=0,releases=0;
        inline static FieldDraw::BorrowedFrame packet{};
        inline static FieldDraw::Constants camera{};
        inline static Sphere sphere{};
        bool Initialize(bool x){assert(x);++initializations;return true;}
        FieldDraw::Status Record(FieldDraw::BorrowedFrame f,const FieldDraw::Constants& c,const Sphere& s) {
            packet=f;camera=c;sphere=s;++draws;return FieldDraw::Status::Recorded;
        }
        bool ShutdownAfterGpuIdle(bool drained){assert(drained);++releases;return true;}
    };
}
static std::unique_ptr<FieldPreview::Owner> g_FieldSpherePreview;
static bool opt=false,play=false,validation=false;
bool ReadEnvironmentFlagOnce(const char* name){assert(!std::strcmp(name,"DX12_UNIFIED_FIELD_SPHERE_PREVIEW"));return opt;}
struct ProjectManager{static bool IsPlaying(){return play;}};
struct GPUDrivenValidation{static bool IsGpuValidationRun(){return validation;}};
void WriteGraphicsLog(const char*){}
using EntityID=unsigned;
inline constexpr EntityID g_kINVALID_ENTITY=0;
struct CameraComponent{bool IsOrthographic=false;};
struct ComponentManager{
    inline static CameraComponent active{};
    template<class> static bool HasComponent(EntityID id){return id==1;}
    template<class T> static T& GetComponentUnchecked(EntityID id){assert(id==1);return active;}
};

using XMMATRIX=FieldDepth::Matrix;
using XMFLOAT4X4=FieldDepth::Matrix;
using FXMMATRIX=const XMMATRIX&;
void XMStoreFloat4x4(XMFLOAT4X4* out,FXMMATRIX from){*out=from;}
XMMATRIX XMMatrixTranspose(FXMMATRIX p){
    XMMATRIX t{};
    for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j)t[i][j]=p[j][i];
    return t;
}
XMMATRIX operator*(FXMMATRIX a, FXMMATRIX b){
    XMMATRIX c{};
    for(unsigned i=0;i<4;++i)for(unsigned j=0;j<4;++j) for(unsigned k=0;k<4;++k)c[i][j]+=a[i][k]*b[k][j];
    return c;
}
static const XMMATRIX identity{{{{1,0,0,0}},{{0,1,0,0}},{{0,0,1,0}},{{0,0,0,1}}}};
static const XMMATRIX perspective{{{{1.25f,0,0,0}},{{0,1.8f,0,0}},{{.003f,.007f,0,1}},{{0,0,.125f,0}}}};
XMMATRIX XMMatrixInverse(const void*,FXMMATRIX p){
    assert(p==perspective);
    return XMMATRIX{{{{.8f,0,0,0}},{{0,1.f/1.8f,0,0}},{{0,0,0,8}},{{-.003f*.8f,-.007f/1.8f,1,0}}}};
}
struct Camera {
    static EntityID GetCameraEntity(){return 1;}
    static void GetCameraMatrices(EntityID id,XMMATRIX& v,XMMATRIX& p){assert(id==1);v=identity;p=perspective;}
};
template<class T> struct Ptr {
    T* value=nullptr;
    T* Get() const{return value;}
    explicit operator bool() const{return !!value;}
    T* operator->() const{return value;}
};
struct DepthHeap{D3D12_CPU_DESCRIPTOR_HANDLE GetCPUDescriptorHandleForHeapStart(){return {51};}};
struct ScenePasses{
    static void TryFieldSpherePreview();
    static void ReleaseFieldSpherePreview(bool);
    inline static Ptr<ID3D12Device> m_Device{};
    inline static Ptr<ID3D12GraphicsCommandList> m_CommandList{};
    inline static Ptr<DepthHeap> m_DsvHeap{};
    inline static constexpr UINT g_kGEOMETRY_GBUFFER_COUNT=6;
    inline static D3D12_VIEWPORT m_Viewport{0,0,100,50,0,1};
    inline static D3D12_RECT m_ScissorRect{0,0,100,50};
    inline static std::array<Ptr<ID3D12Resource>,6> m_GBufferTargets{};
    inline static auto m_kDeferredRtvFormats=FieldDraw::TargetFormats;
    inline static const std::array<D3D12_CPU_DESCRIPTOR_HANDLE,6> m_GBufferRtvHandles{{{1},{2},{3},{4},{5},{6}}};
    inline static bool m_UseLowResDepth=false;
    inline static Ptr<ID3D12Resource> m_LowResDepthBuffer{};
    inline static Ptr<ID3D12Resource> m_DepthStencilBuffer{};
    inline static D3D12_CPU_DESCRIPTOR_HANDLE m_LowResDsvHandle{52};
};
'''

CASES = r'''
#include <cstdio>
int main(int argc,char**) {
    using S=ScenePasses;
    using O=FieldPreview::Owner;
    opt=argc>1;
    ID3D12Device device;
    alignas(void*) std::byte list[64]{};
    DepthHeap heap{};
    std::array<ID3D12Resource,8> resources;
    S::m_Device.value=&device;
    S::m_CommandList.value=reinterpret_cast<ID3D12GraphicsCommandList*>(list);
    S::m_DsvHeap.value=&heap;
    for(unsigned i=0;i<6;++i) S::m_GBufferTargets[i].value=&resources[i];
    S::m_LowResDepthBuffer.value=&resources[6];
    S::m_DepthStencilBuffer.value=&resources[7];
    if(!opt) {
        S::TryFieldSpherePreview();
        S::ReleaseFieldSpherePreview(false);
        assert(!O::draws && !O::initializations && !O::releases);
        return 0;
    }
    play=true;
    S::TryFieldSpherePreview();
    play=false;
    validation=true;
    S::TryFieldSpherePreview();
    validation=false;
    ComponentManager::active.IsOrthographic=true;
    S::TryFieldSpherePreview();
    ComponentManager::active.IsOrthographic=false;
    S::m_GBufferTargets[4].value=nullptr;
    S::TryFieldSpherePreview();
    S::m_GBufferTargets[4].value=&resources[4];
    assert(!O::draws && !g_FieldSpherePreview);
    S::TryFieldSpherePreview();
    assert(O::draws==1 && O::packet.depth.resource==&resources[7] && O::packet.depth.handle.ptr==51);
    assert(O::packet.targets[2].view.Format==DXGI_FORMAT_R32_FLOAT && O::packet.targets[2].handle.ptr==3);
    assert(O::packet.viewport.Width==100 && O::packet.scissor.bottom==50);
    assert(O::camera.albedoDepthError[3]>0 && O::camera.albedoDepthError[3]<.01f);
    assert(O::camera.sphereTolerance[1]==96 && O::camera.sphereTolerance[2]==1.015625f);
    assert(O::sphere.z==5 && O::sphere.radius==1 && O::camera.projection[2]==.003f);
    S::m_UseLowResDepth=true;
    S::TryFieldSpherePreview();
    assert(O::draws==2 && O::packet.depth.resource==&resources[6] && O::packet.depth.handle.ptr==52);
    S::ReleaseFieldSpherePreview(true);
    assert(O::releases==1 && !g_FieldSpherePreview);
    std::puts("Field Sphere ScenePasses hook: opt-in/disabled/play/mesh-validation and full/low depth routing passed.");
}
'''

def find(lines, start, end):
    return lines[lines.index(start):lines.index(end, lines.index(start))]


def main():
    scene = (ROOT / "source/rendering/scenepasses.cpp").read_text(encoding="utf-8-sig")
    gpu = (ROOT / "source/rendering/graphicsdevice.cpp").read_text(encoding="utf-8-sig")
    hook = find(scene, "void ScenePasses::TryFieldSpherePreview()", "void ScenePasses::EndScenePass()")
    deferred = find(scene, "void ScenePasses::EndScenePass()", "void ScenePasses::RenderVelocityBuffer()")
    assert deferred.count("TryFieldSpherePreview();") == 2
    for start in ("m_CommandList->ResourceBarrier(_countof(afterCompute), afterCompute);",
                  "m_CommandList->ResourceBarrier(barrierCount, barriers);"):
        assert "TryFieldSpherePreview();" in deferred.split(start, 1)[1].split("return;", 1)[0]
    teardown = gpu.split("void GraphicsDevice::Uninit()", 1)[1]
    assert teardown.index("WaitForGpuIdle()") < teardown.index("ReleaseFieldSpherePreview(gpuDrained)")         < teardown.index("AssetThumbnailManager::Shutdown()")
    with tempfile.TemporaryDirectory(prefix="field-scene-hook-") as tmp:
        src, exe = Path(tmp) / "hook.cpp", Path(tmp) / "hook"
        src.write_text(PRELUDE + hook + CASES, encoding="utf-8")
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run([*cxx, "-O2", "-std=c++20", "-Wall", "-Wextra", "-Werror", "-pedantic",
                        "-I" + str(ROOT / "source"), "-I" + str(ROOT / "tools/test_support/field_preview_d3d12"),
                        src, "-o", exe], check=True, timeout=45)
        subprocess.run([exe], check=True, timeout=10)
        subprocess.run([exe, "opt-in"], check=True, timeout=10)


if __name__ == "__main__":
    main()
