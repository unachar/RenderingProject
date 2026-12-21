"""Run the three *production* Bloom entry points against a CPU Vulkan ICD.

DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include VK_ICD_FILENAMES=/path/to/lvp.json \
python3 tools/test_bloom_view_visibility.py
Optional --bench includes Vulkan timestamps for both dispatches and their memory dependency.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"
ENTRIES = ("BloomCombine", "BloomVisibility", "BloomCombineCached")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="bloom-view-vis-") as scratch:
        wd = Path(scratch)
        def run(*cmd):
            subprocess.run([str(x) for x in cmd], cwd=wd, check=True)
        dxc = os.environ.get("DXC", "dxc")
        for e in ENTRIES:
            for model, extra in (("cs_6_0", []), ("cs_6_2", ["-enable-16bit-types", "-DRP_NATIVE_16BIT=1"])):
                run(dxc, "-E", e, "-T", model, "-HV", "2021", "-O3", "-WX", "-Ges", *extra,
                    SHADERS / "BloomCS.hlsl", "-Fo", wd / "prod.dxil", "-Fc", wd / "dis.ll")
                asm = (wd / "dis.ll").read_text()
                assert asm.count("call void @dx.op.barrier(") == (0 if e == "BloomCombineCached" else 7)
            run(dxc, "-T", "cs_6_0", "-E", e, "-spirv", "-fspv-target-env=vulkan1.2",
                "-fvk-use-dx-layout", "-fvk-t-shift", 4, 0, "-fvk-s-shift", 10, 0,
                "-fvk-u-shift", 11, 0, "-HV", "2021", "-WX", "-Ges", "-O3",
                SHADERS / "BloomCS.hlsl", "-Fo", e + ".spv")

        # Reuse the repository's software-device-only Vulkan setup. No production
        # shader substitution: all six SRVs, sampler, four CBs and output are real.
        h = (ROOT / "tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        for old, new in (
            ("class Harness {", "struct Harness {"),
            ("LayoutBinding, 7>", "LayoutBinding, 12>"),
            ("binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER",
             "binding < 4 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding < 10 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : "
             "binding == 10 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE"),
            ("{{Kind(0), 1}, {Kind(1), 6}}", "{{Kind(0),8}, {Kind(4),12}, {Kind(10),2}, {Kind(11),2}}"),
            ("dp.poolSizeCount = 2;", "dp.poolSizeCount = 4;"), ("dp.maxSets = 1;", "dp.maxSets = 2;"),
        ):
            assert h.count(old) == 1
            h = h.replace(old, new)
        (wd / "harness.inc").write_text(h)
        run(os.environ.get("CXX", "c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
            "-I"+os.environ.get("VULKAN_INCLUDE", "/usr/include"), "-I"+str(ROOT / "source"), "-I"+str(wd),
            ROOT / "tools/bloom_view_visibility_vulkan.cpp", "-l:libvulkan.so.1", "-o", "run")
        run(wd / "run", *(["--bench"] if args.bench else []))


if __name__ == "__main__":
    main()
