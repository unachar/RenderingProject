"""Check the production reserved-texture CPU metadata builder, including retire-on-replace.

The caller's packed-mip description is mocked; this does not create or execute
D3D tile mappings. Compare every CPU record a subsequent promotion/eviction can read.
"""
import os
from pathlib import Path
import shutil
import subprocess
from tempfile import TemporaryDirectory


def test_reserved_mip_metadata():
    source = (Path(__file__).resolve().parents[1] / "source/assets/texturemanager.cpp").read_text(encoding="utf-8-sig")

    def section(start, stop):
        a = source.index(start)
        return source[a:source.index(stop, a)]

    fixture = r"""
#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <vector>
#if defined(_MSC_VER)
#include <unknwn.h>
#else
using HRESULT = long; using ULONG = unsigned long; using REFIID = int;
constexpr HRESULT S_OK=0, E_POINTER=-1, E_NOINTERFACE=-2;
#define STDMETHODCALLTYPE
#define __uuidof(T) 1
struct IUnknown {
    virtual HRESULT QueryInterface(REFIID, void**) = 0;
    virtual ULONG AddRef() = 0;
    virtual ULONG Release() = 0;
};
#endif
using namespace std;
using UINT = unsigned; using LONG_PTR = intptr_t; using UINT64 = uint64_t;
struct ID3D12Heap {
    struct Desc { uint64_t SizeInBytes; };
    Desc GetDesc() const { return {65536}; }
};
template<class T> using ComPtr = shared_ptr<T>;
""" + section("struct TextureMipUploadData", "static constexpr GUID g_TextureHeapLifetimeId") + section(
        "static void ReleaseReplacedStreamingPixels(", "static ComPtr<ID3D12CommandAllocator>") + r"""
struct Image { const uint8_t* pixels; size_t rowPitch, slicePitch; };
struct Scratch {
    mutable unsigned reads = 0;
    array<uint8_t, 1024> bytes;
    array<Image, 16> data;
    int missing;
    explicit Scratch(int missing) : missing(missing) {
        for (size_t i=0; i<bytes.size(); ++i) bytes[i] = uint8_t(i*37u+3u);
        for (size_t i=0; i<data.size(); ++i) data[i] = {bytes.data()+i*17, 32-i, 3*(32-i)};
    }
    const Image* GetImage(unsigned i, int, int) const {
        ++reads;
        return int(i)==missing ? nullptr : &data.at(i);
    }
};
struct Tiling { unsigned WidthInTiles, HeightInTiles, DepthInTiles; };
using Tilings = array<Tiling, 16>;
struct Meta { UINT mipLevels; };
struct Packed { UINT NumStandardMips; };
uint64_t g_StreamingFrame = 130;
shared_ptr<TextureStreamingState> build(Meta metadata, Packed packed, const Scratch& image,
                                        const Tilings& tilings, shared_ptr<ID3D12Heap> residentHeap) {
""" + section("    const UINT standardMipCount =", "    UINT firstResidentTile;") + section(
        "    auto streaming = make_shared<TextureStreamingState>();", "    auto* lifetime =") + r"""
    return streaming;
}
vector<TextureMipUploadData> refMips(UINT count, UINT standard, UINT first, const Scratch& image, const Tilings& tiles) {
    vector<TextureMipUploadData> records(count);
    for (UINT mip=0; mip<count; ++mip) {
        const auto* im = image.GetImage(mip,0,0);
        if (!im) continue;
        auto& rec = records[mip];
        if (mip<first) rec.Pixels.assign(im->pixels, im->pixels+im->slicePitch);
        rec.RowPitch = im->rowPitch;
        rec.SlicePitch = im->slicePitch;
        if (mip<standard) rec.TileCount = tiles[mip].WidthInTiles * tiles[mip].HeightInTiles * tiles[mip].DepthInTiles;
    }
    return records;
}
int main() {
    uint64_t cases = 0, oldReads = 0, newReads = 0;
    Tilings tiles{};
    for (UINT i=0; i<tiles.size(); ++i) tiles[i] = {i+1, 3*i+1, 1};
    ReleaseReplacedStreamingPixels(nullptr);
    for (UINT count=4; count<=15; ++count)
    for (UINT standard=0; standard<=count; ++standard) {
        UINT first = standard>2 ? standard-2 : 0;
        // A missing tail image fails before this cache-building block in the
        // loader. Missing finer source images are representable empty records.
        for (int missing=-1; missing<int(first); ++missing) {
            Scratch image(missing);
            auto ref = refMips(count, standard, first, image, tiles);
            oldReads+=image.reads;
            image.reads=0;
            auto tail = make_shared<ID3D12Heap>();
            auto state = build({count}, {standard}, image, tiles, tail);
            newReads+=image.reads;
            assert(image.reads==first && state->Mips.size()==first && state->TileHeaps.size()==first);
            assert(state->TailHeap == tail && state->ResidentBytes==65536);
            assert(state->MostDetailedResidentMip==first && state->TailFirstMip==first);
            assert(state->StandardMipCount==standard && state->TotalMipCount==count);
            for (UINT mip=first; mip>0;) { // promote tail -> mip zero
                --mip;
                const auto& a=state->Mips.at(mip); const auto& b=ref.at(mip);
                assert(a.RowPitch==b.RowPitch && a.SlicePitch==b.SlicePitch && a.TileCount==b.TileCount);
                assert(a.Pixels==b.Pixels);
                state->TileHeaps[mip] = make_shared<ID3D12Heap>();
            }
            for (UINT mip=0; mip<first; ++mip)  // tile count read while evicting back to the tail
                assert(state->Mips.at(mip).TileCount==ref.at(mip).TileCount);
            // Use the production resource-attached IUnknown, the sole non-manager
            // holder of the streaming state. No local strong heap/state owners
            // remain after publication; the resources below are weak observers.
            vector<weak_ptr<ID3D12Heap>> keptHeaps(state->TileHeaps.begin(), state->TileHeaps.end());
            weak_ptr<TextureStreamingState> oldState = state;
            weak_ptr<ID3D12Heap> originalTail = tail;
            tail.reset();
            auto* pin = new TextureHeapLifetime(state);
            pin->AddRef();
            ReleaseReplacedStreamingPixels(state);
            state.reset();
            auto stillPinned = pin->Release();
            assert(stillPinned==1);
            {
                auto borrowed = oldState.lock();
                assert(borrowed && borrowed->Mips.capacity()==0 && !originalTail.expired());
                assert(borrowed->TailHeap==originalTail.lock() && borrowed->TileHeaps.size()==keptHeaps.size());
                for (size_t i=0; i<keptHeaps.size(); ++i)
                    assert(!keptHeaps[i].expired() && borrowed->TileHeaps[i]==keptHeaps[i].lock());
            }
            auto lastRelease = pin->Release();
            assert(lastRelease==0 && oldState.expired() && originalTail.expired());
            for (auto& heap : keptHeaps) assert(heap.expired());
            ++cases;
        }
    }
    printf("%llu CPU-cache builds matched, GetImage lookups %llu -> %llu; one record %zu bytes\n",
           (unsigned long long)cases,(unsigned long long)oldReads,(unsigned long long)newReads,
           sizeof(TextureMipUploadData));
    // Representative layout only; packed-mip boundaries are chosen by the device.
    printf("12 levels, 6 standard, 4 evictable: %zu -> %zu metadata bytes/texture (x64 fixture)\n",
           12*sizeof(TextureMipUploadData),4*sizeof(TextureMipUploadData));
}
"""
    compiler = os.environ.get("CXX") or ("cl" if shutil.which("cl") else "c++")
    flags = ["/nologo", "/std:c++20", "/EHsc", "/O2"] if Path(compiler).stem.lower() == "cl" else [
        "-std=c++20", "-O2", "-Wall", "-Wextra", "-Werror", "-o", "check.exe"]
    with TemporaryDirectory() as tmp:
        work = Path(tmp)
        (work / "check.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run([compiler, *flags, "check.cpp"], cwd=tmp, check=True, timeout=60)
        subprocess.run([work / "check.exe"], cwd=tmp, check=True, timeout=30)


if __name__ == "__main__":
    test_reserved_mip_metadata()
