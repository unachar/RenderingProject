"""Run with DXC on PATH or the project's restored DXC package. No GPU required."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader/hlsl"


def test_fog_directional_shadow():
    version = ET.parse(ROOT / "config/msbuild/Directory.Build.props").findtext(".//{*}DirectXShaderCompilerPackageVersion")
    package = ROOT / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
    dxc = os.environ.get("DXC") or (package if package.exists() else shutil.which("dxc"))
    assert dxc, "Restore the DXC package or set DXC to the executable"

    with tempfile.TemporaryDirectory(prefix="fog_shadow_") as tmp:
        folder = Path(tmp)

        def compile_entry(path, entry, *defines, target="cs_6_5"):
            asm = folder / "fog.ll"
            subprocess.run([dxc, "-T", target, "-HV", "2021", "-O3", "-WX", "-E", entry,
                            "-I", HLSL, *defines, "-Fo", asm.with_suffix(".dxil"), "-Fc", asm, path], check=True)
            return asm.read_text(encoding="utf-8")

        shader = HLSL / "AdvancedEffectsCS.hlsl"
        effects = shader.read_text(encoding="utf-8-sig")
        entries = re.findall(r"\[numthreads\([^)]*\)\]\s*void (\w+)", effects)
        assert {"FogInject", "FogIntegrate", "ResolveHalf", "DofHalf", "UpsampleLens"} <= set(entries)
        for raster in (False, True):
            defines = ["-DFOG_NO_RAY_QUERY=1"] if raster else []
            target = "cs_6_0" if raster else "cs_6_5"
            for entry in entries:
                if entry != "FogInject":
                    other = compile_entry(shader, entry, *defines, target=target)
                    assert "FogShadowMap" not in other and "Raytracing tier" not in other, entry
            asm = compile_entry(shader, "FogInject", *defines, target=target)
            for name, binding in (("LightParams", "cb3"), ("FogShadowMap", "t9"), ("FogShadowSampler", "s2")):
                assert re.search(r"^; " + name + r"\s+.*\b" + binding + r"\b", asm, re.M), name
            assert "call %dx.types.ResRet.f32 @dx.op.sampleCmpLevelZero" in asm
            assert ("Raytracing tier 1.1" in asm) == (not raster)
            assert ("ShadowScene" in asm) == (not raster)
            assert ("@dx.op.rayQuery_TraceRayInline" in asm) == (not raster)

        # Constant-fold the production visibility code. Substitute only the sampler:
        # layer 0 contains a blocker at z=0.5, layer 1 is clear. Count filtered reads.
        common = (HLSL / "common.hlsl").read_text(encoding="utf-8-sig")
        mapping = common[common.index("uint VirtualShadowResidencyRowCommon("):
                         common.index("\n#endif", common.index("float CascadedShadowLevelInteriorCommon("))]
        visibility = effects[effects.index("float FroxelDirectionalVisibility("):effects.index("float TraceVisibility(")]
        visibility = visibility.replace("FogShadowMap.SampleCmpLevelZero", "Compare")
        # Expand only this constant-input probe. DXC [unroll] loses loop-carried
        # hasFine on an early return; the shipped shader uses [loop] instead.
        head, rest = visibility.split("[loop] for (int level = 0; level < levels; ++level)\n    {")
        body, tail = rest.split("return fine;")
        visibility = head + "\n".join(
            f"if ({level} < levels) do {{ const int level = {level};" + body + " while (false);"
            for level in range(4)
        ) + "return fine;" + tail
        probe = folder / "probe.hlsl"
        probe.write_text("""
#define MAX_SHADER_LIGHTS 2
static float4 LightCount, LightShadowData[2], VirtualShadowGlobal, ShadowDebugGlobal;
static float4x4 LightViewProjections[2], VirtualShadowViewProjections[4];
static float4 VirtualShadowParams[4], VirtualShadowPageOrigins[4];
static uint4 VirtualShadowResidency[16];
static uint reads;
static const uint FogShadowSampler = 0;
float Compare(uint unused, float3 uvLayer, float depth) {
    reads++;
    return depth <= (uvLayer.z == 0 ? 0.5 : 1.0);
}
""" + mapping + visibility + """
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Test() {
    float4x4 identity = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    LightViewProjections[1] = VirtualShadowViewProjections[0] = VirtualShadowViewProjections[1] = identity;
    LightCount.x = 2;
    LightShadowData[0].x = -1;
    float3 front = float3(0, 0, .25), back = float3(0, 0, .75);
    uint errors = FroxelDirectionalVisibility(back, 0) != 1;
    errors += uint(FroxelDirectionalVisibility(back, 1) != 1);
    errors += uint(FroxelDirectionalVisibility(back, 3) != 1);
    errors += uint(FroxelDirectionalVisibility(float3(2, 0, .75), 2) != 1 || reads != 0);
    errors += uint(FroxelDirectionalVisibility(front, 2) != 1);
    errors += uint(FroxelDirectionalVisibility(back, 2) != 0 || reads != 2);
    LightShadowData[1].w = -0.001;
    VirtualShadowGlobal = float4(2, 2, 0, .25);
    VirtualShadowParams[1].x = 1;
    errors += uint(FroxelDirectionalVisibility(back, 2) != 0 || reads != 3);
    // Exactly halfway across the overlap: both levels must be sampled.
    errors += uint(abs(FroxelDirectionalVisibility(float3(.875, 0, .75), 2) - .5) > 1e-6 || reads != 5);
    VirtualShadowGlobal.x = 1;
    VirtualShadowResidency[0] = VirtualShadowResidency[4] = 0;
    ShadowDebugGlobal.z = 4;
    VirtualShadowPageOrigins[0].z = VirtualShadowPageOrigins[1].z = 4;
    errors += uint(FroxelDirectionalVisibility(back, 2) != 1 || reads != 5); // no resident pages
    VirtualShadowResidency[4].z = 4;
    errors += uint(FroxelDirectionalVisibility(back, 2) != 1 || reads != 6); // coarse only
    VirtualShadowResidency[0].z = 4;
    errors += uint(FroxelDirectionalVisibility(back, 2) != 0 || reads != 7); // fine replaces coarse
    Result[uint2(0, 0)] = errors;
}
""", encoding="utf-8")
        asm = compile_entry(probe, "Test")
        store = next(line for line in asm.splitlines() if "call void @dx.op.textureStore" in line)
        assert "i32 undef, i32 0," in store, store
        print("PASS: raster/DXR fog bindings, depth segment, cascade blend, page residency and PCF budget")


if __name__ == "__main__":
    test_fog_directional_shadow()
