"""Validate RayOrder's producer/consumer and fallback without a GPU.
Run in a VS x64 developer shell: python tools/ssgi_ray_order_test.py
"""
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"


def test_ssgi_ray_order():
    project = ET.parse(ROOT / "DirectX12.vcxproj")
    props = ET.parse(ROOT / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = ROOT / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
    cpp = (ROOT / "source/rendering/screenspaceeffects.cpp").read_text(encoding="utf-8")
    producer = (SHADERS / "RayBinningCS.hlsl").read_text(encoding="utf-8")
    consumer = (SHADERS / "SsgiDeinterleavedCS.hlsl").read_text(encoding="utf-8")
    assert cpp.count("commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1)") >= 2
    assert "g_RayGroups.X * g_RayGroups.Y * 64u" in cpp
    assert "g_RayGroups.X && RendererSettings::GetSsgiEnabled()" in cpp
    assert "CreateShaderResourceView(nullptr, &historySrv, Cpu(RendererState::g_kSSGI_SRV_INDEX))" in cpp
    assert all("[numthreads(64, 1, 1)]" in shader for shader in (producer, consumer))

    def between(text, start, stop):
        begin = text.index(start)
        return text[begin:text.index(stop, begin)]

    # Reuse the production dispatch, pipeline selection and HLSL address calculations.
    fixture = FIXTURE.replace("@SHAPE@", between(cpp, "struct RayOrderDispatch", "struct alignas(16) Constants"))
    fixture = fixture.replace("@LOADER@", between(cpp, "static bool LoadRayOrderPipeline", "bool CreateTexture("))
    fixture = fixture.replace("@WRITE@", between(producer, "uint tilesX =", "if (FeatureFlags.x"))
    fixture = fixture.replace("@READ@", between(consumer, "uint tilesX =", "if (linearIndex =="))
    with tempfile.TemporaryDirectory(prefix="ssgi_order_") as tmp:
        work = Path(tmp)
        (work / "test.cpp").write_text(fixture, encoding="utf-8")
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/O2", "test.cpp"], cwd=work, check=True)
        subprocess.run([work / "test.exe"], cwd=work, check=True)

        for name in ("RayBinningCS", "SsgiDeinterleavedCS"):
            shader = SHADERS / (name + ".hlsl")
            item = next(item for item in project.findall(".//{*}FxCompile")
                        if item.get("Include", "").endswith(shader.name))
            outputs = item.findall("{*}ObjectFileOutput")
            assert len(outputs) == 2 and all(o.text.endswith("%(Filename).2d.cso") for o in outputs)
            for path in (name + ".2d.cso", name + ".cso", name + ".hlsl"):
                assert path in cpp
            subprocess.run(["fxc", "/nologo", "/T", "cs_5_1", "/E", "main", "/Fo", name + ".2d.cso", shader],
                           cwd=work, check=True)
            profiles = ["cs_6_0", "cs_6_6"] + (["cs_6_10"] if name == "RayBinningCS" else [])
            for profile in profiles:
                defines = ["-DUSE_SM610=1"] if profile == "cs_6_10" else []
                subprocess.run([dxc, "-T", profile, "-E", "main2D", "-DRP_TILED_DISPATCH=1", *defines,
                                "-HV", "2021", "-O3", "-Fo", name + profile + ".dxil", shader], cwd=work, check=True)
        print("PASS: FXC 5.1 and DXC 6.0/6.6/6.10 (7 shader variants)")


FIXTURE = r"""
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <vector>
using uint = unsigned;
struct uint2 { uint x, y; };
uint2 operator*(uint2 v, uint s) { return {v.x * s, v.y * s}; }
uint2 operator+(uint2 a, uint2 b) { return {a.x + b.x, a.y + b.y}; }
@SHAPE@

// Exercise real pipeline selection independently of the D3D device and compiler.
template<class T> struct ComPtr {
    bool ready = false;
    operator bool() const { return ready; }
    T* Get() const { return nullptr; }
};
namespace Debug { void Log(const char*, ...) {} }
static bool g_TiledRayOrder;
static bool hasTiled, hasLegacy, hasSource, supports610;
static int sourceRequests;
static bool LoadPipeline(const wchar_t*, ComPtr<ID3D12PipelineState>&, bool optional = false) {
    return optional ? hasTiled : hasLegacy;
}
static bool CreateScreenPipeline(ID3DBlob*, ComPtr<ID3D12PipelineState>&) { return true; }
static HRESULT DxcCompileFromFileCompat(const wchar_t*, const D3D_SHADER_MACRO* macros, ID3DInclude*,
                                         const char* entry, const char* profile, UINT, UINT,
                                         ComPtr<ID3DBlob>* result, ComPtr<ID3DBlob>*) {
    ++sourceRequests;
    assert(!strcmp(entry, "main2D") && !strcmp(macros[0].Name, "RP_TILED_DISPATCH"));
    const bool sm610 = !strcmp(profile, "cs_6_10");
    assert(sm610 || !strcmp(profile, "cs_6_0"));
    assert(sm610 == (macros[1].Name != nullptr));
    result->ready = hasSource && (!sm610 || supports610);
    return result->ready ? S_OK : E_FAIL;
}
@LOADER@

void testPipelines() {
    ComPtr<ID3D12PipelineState> output;
    auto load = [&](bool sm610) { return LoadRayOrderPipeline(L"source", L"tiled", L"old", sm610, output); };
    for (int pair = 0; pair < 4; ++pair) {
        hasLegacy = g_TiledRayOrder = true;
        hasTiled = pair & 1;
        assert(load(false));
        hasTiled = pair & 2;
        assert(load(false));
        assert(g_TiledRayOrder == (pair == 3));
    }
    hasTiled = hasLegacy = false;
    assert(!load(false));
    hasSource = g_TiledRayOrder = true;
    sourceRequests = 0;
    assert(load(true) && g_TiledRayOrder && sourceRequests == 2);
    supports610 = true;
    assert(load(true) && sourceRequests == 3);
}

void check(uint w, uint h, bool tiled, bool binning) {
    const auto shape = RayOrderGroups(w, h, tiled);
    const uint count = ((w+7)/8)*((h+7)/8);
    if (!tiled && count > 65535) {
        assert(!shape.X && !shape.Y);
        return;
    }
    assert(shape.X * shape.Y == count && shape.X <= 65535 && shape.Y <= 65535);
    if (tiled) assert(shape.X == (w+7)/8 && shape.Y == (h+7)/8);
    else assert(shape.X == count && shape.Y == 1);
    uint2 FullExtent{w, h};
    constexpr uint sentinel = 0xffffffffu;
    std::vector<uint> RayOrder(count*64, sentinel - 1);
    std::vector<uint8_t> seen(w*h);
    for (uint y = 0; y < shape.Y; ++y) for (uint x = 0; x < shape.X; ++x) {
        uint2 groupId{x, y};
        for (uint lane = 0; lane < 64; ++lane) {
            @WRITE@
            // Enabled binning permutes slots within a tile, never across tiles.
            uint slot = tileIndex * 64u + (binning ? 63 - lane : lane);
            assert(slot < RayOrder.size() && RayOrder[slot] == sentinel - 1);
            RayOrder[slot] = pixel.x < w && pixel.y < h ? pixel.y * w + pixel.x : sentinel;
        }
    }
    uint padding = 0;
    for (uint y = 0; y < shape.Y; ++y) for (uint x = 0; x < shape.X * 64; ++x) {
        uint2 dispatchThreadId{x,y};
        @READ@
        if (linearIndex == sentinel) { ++padding; continue; }
        assert(linearIndex < w*h && !seen[linearIndex]++);
    }
    for (auto visits : seen) assert(visits == 1);
    assert(padding == count * 64 - w*h);
}

int main() {
    testPipelines();
    for (bool tiled : {false,true}) {
        for (auto extent : {uint2{0,1}, {1,0}, {16385,8}, {8,16385}, {UINT_MAX,UINT_MAX}})
            assert(!RayOrderGroups(extent.x, extent.y, tiled).X);
        for (bool binning : {false,true}) {
            for (auto extent : {uint2{1,1}, {17,9}, {1279,719}, {1920,1080}, {2040,2056},
                                {2048,2048}, {3840,2160}, {3841,2161}})
                check(extent.x, extent.y, tiled, binning);
        }
    }
    auto limit = RayOrderGroups(16384, 16384, true);
    assert(limit.X == 2048 && limit.Y == 2048 && limit.X * limit.Y * 64u == 268435456u);
    puts("PASS: PSO compatibility, invalid extents, 65535/65536 boundary, pixel bijection and padding through odd 4K");
}
"""

if __name__ == "__main__":
    test_ssgi_ray_order()
