"""Compile the actual optional preview service with a native-shaped backend."""
import os
from pathlib import Path
import shlex
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]

ADAPTER = r'''
#include "rendering/field/fieldvolumeeditorpreview.h"
#include "rendering/field/fieldopticalpreviewjob.h"
#include <cassert>
#include <chrono>
#include <cstring>
#include <future>
#include <memory>
#include <optional>
#include <thread>

inline bool opt=false,sparseOpt=false,missingSparse=false,rejectSparse=false;
inline std::uint64_t currentFence=10, completeFence=0;
inline unsigned records=0, uploads=0, sparseRecords=0, denseRecords=0, sparseReads=0;
bool ReadEnvironmentFlagOnce(const char* name){
    if (!std::strcmp(name,"DX12_UNIFIED_FIELD_VOLUME_PREVIEW_SPARSE")) return sparseOpt;
    assert(!std::strcmp(name,"DX12_UNIFIED_FIELD_VOLUME_PREVIEW"));return opt;
}
struct GraphicsDevice {
    static int GetDevice(){return 1;} static int GetCommandList(){return 2;}
    static std::uint64_t GetPendingSubmissionFence(){return currentFence;}
    static std::uint64_t GetCompletedFence(){return completeFence;}
    static bool IsDeviceRemoved(){return false;}
};
struct FrameConstants{static int GetCbvHeap(){return 3;}};
struct GpuMemoryBudget{
    inline static struct {bool Valid;std::uint64_t Target,Usage;} Stats{true,4194304,0};
};
struct ID3DBlob {
    void* GetBufferPointer(){return this;}
    std::size_t GetBufferSize(){return 16;}
};
namespace Microsoft::WRL {
    template<class T>struct ComPtr {
        T* value=nullptr;
        T** operator&(){return &value;}
        T* operator->(){return value;}
        explicit operator bool()const{return value;}
    };
}
#define FAILED(x) ((x)<0)
int D3DReadFileToBlob(const wchar_t* file,ID3DBlob** ptr){
    static ID3DBlob dense,sparse;
    if (std::wstring_view(file)==L"shader/hlsl/build/UnifiedFieldOpticalFroxelPreviewSparseCS.SparseV1.cso") {
        ++sparseReads;
        if (missingSparse) return -1;
        *ptr=&sparse;return 0;
    }
    assert(std::wstring_view(file)==L"shader/hlsl/build/UnifiedFieldOpticalFroxelPreviewCS.Preview.cso");
    *ptr=&dense;
    return 0;
}

namespace UnifiedField::FieldOpticalPreviewD3D12 {
    namespace Job=FieldOpticalPreviewJob;
    struct Config {
        int device,heap;
        struct Code{void* bytes=nullptr;std::size_t size=0;};
        Code code;std::uint64_t headroom;
        Code sparseShader{};
    };
    struct Mock {
        using Config=FieldOpticalPreviewD3D12::Config;
        using Commands=int;
        struct Work { std::array<unsigned char,Job::ReadbackBytes> image{}; bool sparse=false; };
        using Storage=std::unique_ptr<Work>;
        static Job::Status Init(Storage& storage,const Config& cfg){
            assert(cfg.device==1 && cfg.heap==3 && cfg.code.size==16 && cfg.headroom==4194304);
            storage=std::make_unique<Work>();
            storage->sparse=bool(cfg.sparseShader.size) && !rejectSparse;
            return Job::Status::Ready;
        }
        static bool Healthy(const Storage& storage){return bool(storage);}
        static Job::Status RecordCommon(Storage& storage,Commands commands,const Job::PackedTexture& packed,
                                        const Job::Constants& constants,bool update,bool first){
            assert(constants.extentSteps[3]==0);
            assert(commands==2 && packed.Version()==1 && packed.Bytes()==Job::UploadBytes);
            assert(constants.extentSteps[0]==20 && constants.extentSteps[1]==14);
            assert(first==update && (first==(records==0)));
            ++records;uploads+=update;
            for(unsigned y=0;y<14;++y)for(unsigned x=0;x<20;++x) {
                const std::uint16_t rgba[]{0x3c00,0x0,0x0,0x3800};
                std::memcpy(storage->image.data()+y*Job::ReadbackPitch+x*8,rgba,sizeof(rgba));
            }
            return Job::Status::Recorded;
        }
        static Job::Status Record(Storage& s,Commands commands,const Job::PackedTexture& packed,
                                  const Job::Constants& data,bool update,bool first){
            ++denseRecords;
            return RecordCommon(s,commands,packed,data,update,first);
        }
        static Job::Status RecordWithProof(Storage& s,Commands commands,const Job::PackedTexture& packed,
                                           const Job::Constants& data,const Job::SparseConstants& proof,bool update,bool first){
            assert(proof.Usable(data));
            if (s->sparse) ++sparseRecords;
            else ++denseRecords;
            return RecordCommon(s,commands,packed,data,update,first);
        }
        static Job::ReadbackView View(const Storage& data){return {data->image.data(),data->image.size()};}
    };
    using Owner=Job::Owner<Mock>;
}
'''

CASES = r'''
#include <cstdio>
namespace S=UnifiedField::FieldVolumeEditorPreview;
namespace V=UnifiedField::FieldVolumePreview;
int main(int argc,char** argv) {
    const std::string_view mode=argc>1?argv[1]:"off";
    opt=mode!="off" && mode!="sparse-only";
    sparseOpt=mode=="sparse" || mode=="sparse-only" || mode=="missing" || mode=="rejected-pso" || mode=="abandoned";
    missingSparse=mode=="missing";
    rejectSparse=mode=="rejected-pso";
    V::Request r; r.width=20;r.height=14;r.samplesPerRay=8;r.revision=1;
    V::Image image;
    assert(S::Queue(r)==opt);
    if(!opt) {
        S::RecordBeforeEditorDraw();
        assert(!records && !sparseReads && S::Read(1,image)==S::Outcome::Fallback);
        return 0;
    }
    const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(8);
    while(!records && std::chrono::steady_clock::now()<end) {
        S::RecordBeforeEditorDraw();std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    assert(records==1 && uploads==1);
    assert(S::Read(1,image)==S::Outcome::Pending);
    assert(sparseReads==unsigned(sparseOpt));
    const bool useSparse=sparseOpt && !missingSparse && !rejectSparse;
    assert(sparseRecords==unsigned(useSparse) && denseRecords==unsigned(!useSparse));
    completeFence=10;
    if (mode=="abandoned") {
        S::RecordBeforeEditorDraw(); // starts a different recording instance without a completed submission hook
        S::OnFrameSubmitted(10); // reused prediction is not proof for the old exact list
        assert(S::Read(1,image)==S::Outcome::Fallback && records==1 && image.pixels.empty());
        S::ShutdownAfterGraphicsDrain(true);
        return 0;
    }
    if (!sparseOpt || missingSparse) {
        S::RecordBeforeEditorDraw(); // unchanged dense behavior; a prediction is not submission proof
        assert(S::Read(1,image)==S::Outcome::Pending);
    }
    S::OnFrameSubmitted(10);S::RecordBeforeEditorDraw();
    assert(S::Read(1,image)==S::Outcome::Ready && image.revision==1 && image.pixels[0].r==1 &&
           image.pixels[0].opacity==0.5f);
    r.revision=2;r.yawRadians=.2;currentFence=11;
    assert(S::Queue(r));S::RecordBeforeEditorDraw();
    assert(records==2 && uploads==1 && sparseRecords==2u*unsigned(useSparse));
    S::OnFrameSubmitted(12); // mismatched acknowledgement never publishes or overwrites old
    S::RecordBeforeEditorDraw();
    assert(S::Read(2,image)==S::Outcome::Fallback && image.revision==1);
    S::ShutdownAfterGraphicsDrain(true);
    std::puts("Field volume editor service: opt-in, immutable bake reuse, exact fence and CPU fallback passed.");
}
'''

def main():
    project = ET.parse(ROOT / "DirectX12.vcxproj")
    entries = {item.attrib["Include"].rsplit("\\", 1)[-1]: item for item in
               project.findall(".//{*}DxcShader")}
    dense = entries["UnifiedFieldOpticalFroxelPreviewCS.hlsl"]
    sparse = entries["UnifiedFieldOpticalFroxelPreviewSparseCS.hlsl"]
    assert dense.findtext("{*}OutputName") == "UnifiedFieldOpticalFroxelPreviewCS.Preview"
    assert dense.findtext("{*}EntryPointName") == "Preview" and dense.find("{*}StrictIEEE") is None
    assert sparse.findtext("{*}OutputName") == "UnifiedFieldOpticalFroxelPreviewSparseCS.SparseV1"
    assert sparse.findtext("{*}EntryPointName") == "SparseV1" and sparse.findtext("{*}StrictIEEE") == "true"
    native = (ROOT / "source/rendering/field/fieldopticalpreviewd3d12.h").read_text()
    assert "roots[3].InitAsConstants(sizeof(Job::SparseConstants) / sizeof(std::uint32_t), 1)" in native
    assert "CD3DX12_ROOT_SIGNATURE_DESC spec(sparse ? 4u : 3u" in native
    assert "for (const auto* desc : {&optical,&display,&upload,&readback})" in native
    frame = (ROOT / "source/rendering/renderframe.cpp").read_text(encoding="utf-8-sig")
    shutdown = (ROOT / "source/rendering/graphicsdevice.cpp").read_text(encoding="utf-8-sig").split(
        "void GraphicsDevice::Uninit()", 1)[1]
    assert frame.index("RecordBeforeEditorDraw()") < frame.index("SignalFrame(") < frame.index("FieldVolumeEditorPreview::OnFrameSubmitted")
    assert shutdown.index("WaitForGpuIdle()") < shutdown.index("ShutdownAfterGraphicsDrain(gpuDrained)")         < shutdown.index("AssetThumbnailManager::Shutdown()")
    actual = (ROOT / "source/rendering/field/fieldvolumeeditorpreview.cpp").read_text(encoding="utf-8")
    actual = actual[actual.index("namespace UnifiedField::FieldVolumeEditorPreview"):]
    with tempfile.TemporaryDirectory(prefix="field-volume-editor-service-") as tmp:
        src, exe = Path(tmp) / "service.cpp", Path(tmp) / "service"
        src.write_text(ADAPTER + actual + CASES, encoding="utf-8")
        cxx = shlex.split(os.environ.get("CXX", "c++"))
        subprocess.run([*cxx, "-std=c++20", "-O2", "-pthread", "-Wall", "-Wextra", "-Werror", "-pedantic",
                        "-I" + str(ROOT / "source"), src, "-o", exe], check=True, timeout=60)
        subprocess.run([exe], check=True, timeout=10)
        for mode in ["sparse-only", "on", "sparse", "missing", "rejected-pso", "abandoned"]:
            subprocess.run([exe, mode], check=True, timeout=12)


if __name__ == "__main__":
    main()
