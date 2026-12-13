"""python tools/test_nrd_material_ids.py [--warp] (project DXC and NRD SDK).

--warp needs an x64 VS developer shell, the restored NRD Release libraries and Windows Graphics Tools.
Moving material boundaries may show a higher temporal MAE, so the runtime experiment defaults to off.
"""
from pathlib import Path
import subprocess
import sys
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SDK = ROOT / "External/NRD/sdk"
SHADER = ROOT / "shader/hlsl/RaytracingCS.hlsl"


def test_guide():
    shader = SHADER.read_text(encoding="utf-8-sig")
    start = shader.index("\n", shader.index("    NrdMotion[pixel] = -Velocity"))
    block = shader[start:shader.index("    NrdViewZ[pixel] = viewZ;", start)]
    block = block.replace("Material.Load(int3(pixel, 0))", "sampledMaterial")
    block = block.replace("NrdNormalRoughness[pixel] =", "return")
    probe = r'''
#include "NRD.hlsli"
float4 Guide(float3 normal, float4 sampledMaterial, uint4 Features)
{
''' + block + r'''
}
RWTexture2D<uint> Errors;
[numthreads(1,1,1)] void Validate()
{
    uint errors = 0;
    [unroll] for (uint mask = 0; mask < 4; ++mask)
    [unroll] for (uint m = 0; m <= 4; ++m)
    [unroll] for (uint r = 0; r <= 4; ++r)
    {
        float4 data = float4(m * .25, r * .5 - .25, .04, 11);
        float3 N = float3(0, 0, -1);
        float4 guide = Guide(N, data, uint4(0, 0, mask, 0));
        float4 before = NRD_FrontEnd_PackNormalAndRoughness(N, saturate(data.y), 0);
        uint expectedId = (mask == 3 && m >= 2) ? 1 : 0;
        errors += any(guide.xyz != before.xyz) || uint(round(guide.w * 3)) != expectedId;
    }
    Errors[uint2(0,0)] = errors;
}
'''
    props = ET.parse(ROOT / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = ROOT / "packages" / f"Microsoft.Direct3D.DXC.{version}" / "build/native/bin/x64/dxc.exe"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        src = folder / "probe.hlsl"
        assembly = folder / "probe.ll"
        src.write_text(probe, encoding="utf-8")
        subprocess.run([dxc, src, "-E", "Validate", "-T", "cs_6_5", "-HV", "2021", "-O3",
                        "-I", SDK / "Shaders", "-Fc", assembly, "-Fo", folder / "probe.dxil"], check=True)
        store = next(line for line in assembly.read_text().splitlines() if "call void @dx.op.textureStore" in line)
        assert "i32 undef, i32 0," in store, store
        print("NRD guide: 100 cases, normal and roughness unchanged, opt-in IDs match.")



def test_warp():
    """Synthetic A/B, not a prediction for a particular scene or GPU."""
    import os
    import re
    import shutil

    renderer = ROOT / "source/rendering"
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        # Keep the application PCH and disk cache out of this isolated executable.
        for header in ("pch.h", "persistentpsocache.h"):
            (folder / header).write_text("", encoding="utf-8")
        for name in ("nrddenoiser.cpp", "nrddenoiser.h", "envflags.h", "graphicslog.h"):
            shutil.copyfile(renderer / name, folder / name)
        subprocess.run(["cl", "/nologo", "/utf-8", "/std:c++20", "/O2", "/MT", "/EHsc", "/wd4244",
                        f"/I{folder}", f"/I{ROOT / 'source'}", f"/I{SDK / 'Include'}",
                        ROOT / "tools/nrd_specular_material_warp.cpp", SDK / "_Bin/Release/NRD.lib",
                        SDK / "_Build/_deps/shadermake-build/Release/ShaderMakeBlob.lib",
                        "d3dcompiler.lib", "d3d12.lib", "dxgi.lib"], cwd=folder, check=True)
        records = {}
        for enabled in (0, 1):
            env = os.environ.copy()
            key = "DX12_NRD_SPECULAR_MATERIAL_IDS"
            env.pop(key, None)
            if enabled:
                env[key] = "1"
            output = subprocess.check_output([folder / "nrd_specular_material_warp.exe"],
                                             cwd=folder, env=env, text=True)
            print(output, end="")
            for line in output.splitlines():
                if not line.startswith("hash="):
                    continue
                values = dict(re.findall(r"(\w+)=(\S+)", line))
                assert int(values["ids"]) == enabled
                records[enabled, int(values["cb"]), int(values["mode"])] = values
        for cb in (0, 1):
            for mode in (0, 1):
                before = float(records[0, cb, mode]["mae"])
                after = float(records[1, cb, mode]["mae"])
                assert 0 < after < before * .5, (cb, mode, before, after)
            # Uniform radiance: adding an artificial boundary must not materially raise noise.
            assert float(records[1, cb, 2]["interiorRMSE"]) < float(records[0, cb, 2]["interiorRMSE"]) * 1.10
            # IDs cannot fix an unrelated moving reflection on one continuous mirror.
            assert records[0, cb, 3]["hash"] == records[1, cb, 3]["hash"]


if __name__ == "__main__":
    test_guide()
    if "--warp" in sys.argv:
        test_warp()
