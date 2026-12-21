"""Run the active BloomDownsample/Upsample before/after filters on typed Vulkan textures.

DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include VK_ICD_FILENAMES=/path/to/lvp.json \
python3 tools/test_bloom_finite_mip.py [--bench]
"""
import argparse
import os
import re
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"
ENTRIES = ("BloomDownsample", "BloomUpsample")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="bloom-finite-mip-") as tmp:
        wd = Path(tmp)
        def run(*cmd):
            subprocess.run([str(x) for x in cmd], cwd=wd, check=True)
        src = (SHADERS / "BloomCS.hlsl").read_text()
        assert "kBloomBoundedMipInput = 1u << 10u;" in src
        reference = (ROOT / "tools/bloom_finite_mip_reference.hlsli").read_text()
        old = src[:src.index("float3 SampleSource0(")] + reference + src[src.index("float3 LensFlare("):]
        dxc = os.environ.get("DXC", "dxc")
        # Fold the uniform flag to inspect both paths, not just static source.
        insert = src.index("Texture2D<float4> Source0")
        for bits in (0, 1024):
            (wd/"folded.hlsl").write_text(src[:insert] + f"#define Flags {bits}u\n" + src[insert:])
            for e, taps in zip(ENTRIES, (13, 10)):
                run(dxc, "-T", "cs_6_0", "-E", e, "-HV", "2021", "-Ges", "-WX", "-O3",
                    "-I", SHADERS, "folded.hlsl", "-Fo", "fold.dxil", "-Fc", "fold.ll")
                asm = (wd/"fold.ll").read_text()
                predicate = r"icmp u(?:gt|ge|lt|le) i32 [^\n]+, (?:2139095039|2139095040)"
                assert len(re.findall(predicate, asm)) == 3 * (1 + (0 if bits else taps))
                assert asm.count("call %dx.types.ResRet.f32 @dx.op.sampleLevel.") == taps
        for tag, shader in (("old", old), ("new", src)):
            if tag == "new":
                for e in ENTRIES:
                    for model, extra in (("cs_6_0", []), ("cs_6_2", ["-enable-16bit-types","-DRP_NATIVE_16BIT=1"])):
                        run(dxc, "-E", e, "-T", model, "-HV", "2021", "-O3", "-WX", "-Ges", *extra,
                            SHADERS/"BloomCS.hlsl", "-Fo", "prod.dxil")
            for i, decl in enumerate(("cbuffer BloomConstants", "Texture2D<float4> Source0 :", "Texture2D<float4> Source1 :",
                                      "SamplerState LinearClamp :", "RWTexture2D<float4> Destination :")):
                assert shader.count(decl) == 1
                shader = shader.replace(decl, f"[[vk::binding({i})]] " + decl)
            shader = shader.replace("RWTexture2D<float4> Destination :", '[[vk::image_format("rgba16f")]] RWTexture2D<float4> Destination :')
            (wd/"probe.hlsl").write_text(shader)
            for e in ENTRIES:
                run(dxc,"-T","cs_6_0","-E",e,"-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout",
                    "-I",SHADERS,"-HV","2021","-Ges","-O3","-WX","probe.hlsl","-Fo",tag+e+".spv")
        h = (ROOT / "tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        for a,b in (("class Harness {","struct Harness {"),("LayoutBinding, 7>","LayoutBinding, 5>"),
                    ("binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER",
                     "binding==0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding<3 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : "
                     "binding==3 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE"),
                    ("{{Kind(0), 1}, {Kind(1), 6}}","{{Kind(0),1},{Kind(1),2},{Kind(3),1},{Kind(4),1}}"),
                    ("dp.poolSizeCount = 2;", "dp.poolSizeCount = 4;")):
            assert h.count(a)==1
            h=h.replace(a,b)
        (wd/"harness.inc").write_text(h)
        im=(ROOT / "tools/bloom_view_visibility_vulkan.cpp").read_text()
        im=im[im.index("using U ="):im.index("int main(")]
        for a,b in (("bool depth,bool storage","bool full,bool storage"),("components=depth?1:4;","components=full?4:2;"),
                    ("ci.format=depth?VK_FORMAT_R32_SFLOAT:VK_FORMAT_R32G32B32A32_SFLOAT;",
                     "ci.format=full?VK_FORMAT_R32G32B32A32_SFLOAT:VK_FORMAT_R16G16B16A16_SFLOAT;")):
            assert im.count(a)==1
            im=im.replace(a,b)
        (wd/"image.inc").write_text(im)
        run(os.environ.get("CXX","c++"),"-std=c++17","-Wall","-Wextra","-Werror","-pedantic","-O2",
            "-I"+os.environ.get("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),"-I"+str(wd),
            ROOT/"tools/bloom_finite_mip_vulkan.cpp","-l:libvulkan.so.1","-o","run")
        run(wd/"run",*(["--bench"] if args.bench else []))

if __name__ == "__main__":
    main()
