"""GPU visibility resolve: all six G-buffer lanes and actual visibility read requests.

DXC compiles the full production CS. A buffer-backed software Vulkan fixture
uses the same quad gather, share decision, fallback, decode and six stores.
Only the unrelated geometry reconstruction, scene/material lookups and Shade
are deterministic stand-ins. No engine timing or hardware GPU required.
"""
from itertools import product
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / "shader/hlsl"
SHADER = INC / "GPUDrivenVisibilityResolveCS.hlsl"


def reference(source):
    # Freeze the old access/order; let the packed format and decoding evolve.
    # Evaluate the two pose matrices even when the prior material check failed.
    guard = "        [branch] if (share)\n        {\n            GPUInstanceData instance"
    s0 = source.find(guard)
    if s0 >= 0:
        s1 = source.index("        }\n    }\n    GBufferOutput sharedValue",s0)
        inner = source[s0+len("        [branch] if (share)\n        {\n"):s1]
        source = source[:s0] + "".join(line[4:] for line in inner.splitlines(keepends=True)) + source[s1+len("        }\n"):]
    source = source.replace("gSceneMaterials.Load(material * GPU_SCENE_MATERIAL_STRIDE + 60u)", "0u")
    if "void ResolvePacked(uint2 pixel, uint4 payload)" not in source:
        return source
    return source.replace("void ResolvePacked(uint2 pixel, uint4 payload)\n{",
                          "void ResolvePacked(uint2 pixel)\n{\n"
                          "    uint4 payload = Visibility.Load(int3(pixel, 0));").replace(
                              "ResolvePacked(p, ids[i]);", "ResolvePacked(p);")


def fixture(source):
    body = source[source.index("void Store("):]
    body = body.replace("Visibility.GetDimensions(w, h);", "w=Width; h=Height;")
    body = re.sub(r"Visibility\.Load\(int3\((\w+), 0\)\)", r"Payload(\1)", body)
    body = body.replace("HardwareDepth.Load(int3(pixel, 0))", "asfloat(Depth[Ix(pixel)])")
    for i, name in enumerate(("Color","Normal","Depth","Material","Shadow","Emission")):
        scalar = ".x" if name=="Depth" else ""
        body = re.sub(r"Out"+name+r"\[(\w+)\]", r"Output["+str(i)+r"*Stride+Ix(\1)]"+scalar, body)
    # Keep main intact including both loops and their true bounds checks.
    # Model scene records with fixed data, varying the gates relevant to sharing.
    body = body.replace("gSceneInstances[ids[0].x]", "Instance(ids[0].x)").replace(
        "gSceneMaterials.Load4(material * GPU_SCENE_MATERIAL_STRIDE + 32u)", "Metadata(material)")
    # Even mock material IDs model legacy records, odd IDs carry the current header.
    # test_visibility_material_rate.py separately checks the real CPU pack and GPU decode.
    body = body.replace("gSceneMaterials.Load(material * GPU_SCENE_MATERIAL_STRIDE + 60u)", "CachedHint(material)")
    body = body.replace("GPUInstanceData instance = Instance(ids[0].x);",
                        "Reads[Ix(base)] += 65536u; GPUInstanceData instance = Instance(ids[0].x);")
    return r"""
#include "ToonLighting.hlsli"
cbuffer Args : register(b0) { uint Width, Height, Stride, MaterialRate; };
StructuredBuffer<uint4> VisibilityData : register(t0);
StructuredBuffer<uint> Depth : register(t1);
RWStructuredBuffer<float4> Output : register(u0);
RWStructuredBuffer<uint> Reads : register(u1);
uint Ix(uint2 p) {return p.y*Width+p.x;}
uint4 Payload(uint2 p) {Reads[Ix(p)]++;return VisibilityData[Ix(p)];}
struct PSInput3D {float4 Position,Diffuse;float3 Normal;};
struct GBufferOutput {float4 Color,Normal,Depth,Material,Shadow,EmissionAO;};
struct GPUInstanceData {float4x4 World,PreviousWorld;uint MaterialIndex;};
struct NoiseControl {uint Width;};
struct AssetMaterialParameters {NoiseControl Noise[3]; float4 Surface,Parallax;uint4 Textures;};
GPUInstanceData Instance(uint i) {
    GPUInstanceData x=(GPUInstanceData)0; x.MaterialIndex=i&7;
    x.PreviousWorld[2][1]=i&16; return x;
}
uint CachedHint(uint m) {return (m&1u)==0u ? 0u : (m==5u || m==7u ? 1u : 2u);}
uint4 Metadata(uint m) {return uint4(0,m==5?1:0xffffffff,m==7?1:0,0);}
AssetMaterialParameters LoadAssetMaterial(uint m) {
    AssetMaterialParameters x=(AssetMaterialParameters)0; x.Noise[0].Width=m==6;
    return x;
}
uint MaterialGraphProgramSlot(AssetMaterialParameters x) {return 0;}
bool Reconstruct(uint4 id,float2 p,uint2 extent,out PSInput3D s) {
    s=(PSInput3D)0; s.Position=float4(p,.3,1);s.Normal=float3(0,1,0);
    s.Diffuse=float4((id.y&1)*.01,.2,.3,1); return (id.x&8)==0;
}
GBufferOutput Shade(PSInput3D s,uint4 id,uint2 extent) {
    GBufferOutput o; o.Color=float4(s.Position.xy/float2(extent),s.Diffuse.x,1);
    o.Normal=float4(s.Normal,1); o.Depth=.45f; o.Material=float4(id&255u);
    o.Shadow=s.Diffuse; o.EmissionAO=.625f;return o;
}
""" + body


def t36_loads(asm):
    handle, = re.findall(r"(%\d+) = call %dx.types.Handle @dx.op.createHandleFromBinding\("
                         r"i32 217, %dx.types.ResBind \{ i32 36, i32 36, i32 0, i8 0 \}, i32 36, i1 false\)",asm)
    typed = re.findall(r"(%\d+) = call %dx.types.Handle @dx.op.annotateHandle\(i32 216, %dx.types.Handle "+handle+",",asm)
    assert typed, "Missing annotated t36 handle"
    return sum(asm.count("@dx.op.textureLoad.i32(i32 66, %dx.types.Handle "+h+",") for h in typed)


def main():
    src = SHADER.read_text(encoding="utf-8-sig")
    dxc = os.getenv("DXC","dxc")
    with tempfile.TemporaryDirectory(prefix="vis-payload-") as tmp:
        wd = Path(tmp)
        def run(*args):
            subprocess.run(args, cwd=wd, check=True)
        for tag,source in (("before",reference(src)),("after",src)):
            (wd/"fixture.hlsl").write_text(fixture(source))
            run(dxc,"-T","cs_6_5","-E","main","-I",INC,"-WX","-O3","-Ges","-spirv",
                "-fspv-target-env=vulkan1.2","-fvk-t-shift","1","0","-fvk-u-shift","3","0",
                "fixture.hlsl","-Fo",tag+".spv")
        harness = (ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        # Existing harness is 1D. Dispatch full 16x16-pixel production groups.
        harness = harness.replace("vkCmdDispatch(command, groups, 1, 1);",
                                  "vkCmdDispatch(command, groups, 5, 1);")
        (wd/"harness.inc").write_text(harness)
        run(os.getenv("CXX","c++"),"-std=c++17","-Wall","-Wextra","-Werror","-pedantic","-O2",
            "-I"+os.getenv("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),"-I"+tmp,
            ROOT/"tools/visibility_payload_reuse_vulkan.cpp","-l:libvulkan.so.1","-o","check")
        run("./check")
        # The host selects SM6.6 for the triangle-ID resolve independent of binding mode.
        for aa,bindless in product((0,1),repeat=2):
            run(dxc,"-T","cs_6_6","-E","main","-HV","2021","-I",INC,"-WX","-O3","-Ges",
                "-DGEOMETRIC_SPECULAR_AA="+str(aa),"-DRP_BINDLESS="+str(bindless),
                "-DRP_TEXTURE_HEAP_BASE=0",SHADER,"-Fo","prod.dxil","-Fc","prod.ll")
            asm = (wd/"prod.ll").read_text()
            assert "DerivCoarseX" in asm and "DerivCoarseY" in asm, "Material mask lost its footprint"
            assert ("@dx.op.createHandleFromHeap" in asm) == bool(bindless)
            count = t36_loads(asm)
            assert count==1, f"Expected only the quad gather loop to load t36, got {count} load sites"
            print(f"cs_6_6 AA={aa} bindless={bindless}: {count} t36 Texture.Load sites (gather only)")
        # The packed pair is built at the project's default SM6.0, so does not
        # require compute derivatives. It remains the fallback below SM6.6.
        for file,target in (("VisibilityPS.hlsl","ps_6_0"),("GBufferFromVisibilityCS.hlsl","cs_6_0")):
            run(dxc,"-T",target,"-E","main","-HV","2021","-I",INC,"-WX","-O3","-Ges",INC/file,
                "-Fo","packed.dxil")


if __name__ == "__main__":
    main()
