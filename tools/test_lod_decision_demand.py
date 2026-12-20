"""GPU LOD selection: differential full-entry-point dispatches and decision-work counters.

Run with DXC, VULKAN_INCLUDE and a software Vulkan 1.2 ICD. Shader bindings
match production with register class shifts for Vulkan. No geometry, history
or statistic outputs are stubbed. Counters measure requests, not GPU time.
"""
import os
import subprocess
import tempfile
from pathlib import Path

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
INC = ROOT / "shader/hlsl"
SHADER = INC / "GPULODSelectionCS.hlsl"


def legacy(source):
    # Only replace the pre-fallback selected-LOD calculation. Use the original
    # ordering even if future changes introduce a helper for that calculation.
    entry = source.index("[numthreads")
    check = source.index("if (count > 0u && group.Offset < LevelCount", entry)
    start = source.index("{", check) + 1
    end = source.index("[unroll] for (uint fallback", start)
    return (source[:entry] + (TOOLS / "lod_decision_reference.hlsli").read_text() + "\n"
            + source[entry:start] + "\n selected=ReferenceLod(slot,group,count);\n " + source[end:])


def instrument(source):
    # Track only the reachable decision; unused helper functions are discarded.
    # The four exact source-level demand events are counted on the Vulkan device.
    for needle, counter in (("const float4 center =", 0),
                            ("if (size >= gLevels", 1),
                            ("const uint previous = gHistory", 2),
                            ("const GPULODLevel oldLevel =", 3),
                            ("const GPULODLevel nextLevel =", 3)):
        assert needle in source, needle
        source = source.replace(needle, "Observe(" + str(counter) + "); " + needle)
    return source.replace(
        '#include "GPUVisibilityCommon.hlsli"',
        '#include "GPUVisibilityCommon.hlsli"\nRWByteAddressBuffer Demand : register(u3);\n'
        'void Observe(uint k) { uint old; Demand.InterlockedAdd(k * 4, 1, old); }')


def main():
    source = SHADER.read_text(encoding="utf-8-sig")
    dxc = os.getenv("DXC", "dxc")
    with tempfile.TemporaryDirectory(prefix="lod-decision-") as tmp:
        here = Path(tmp)
        def run(*args):
            subprocess.run(args, check=True, cwd=tmp)
        # Dynamic cases use real structured buffers, barriers, fallback and stats.
        args = ("-E", "main", "-HV", "2021", "-I", str(INC), "-O3", "-WX", "-Ges")
        for name, src in (("before", legacy(source)), ("after", source)):
            for suffix, hlsl in (("", instrument(src)), ("-plain", src)):
                (here / "fixture.hlsl").write_text(hlsl)
                run(dxc, *args, "-T", "cs_6_0", "-spirv", "-fspv-target-env=vulkan1.2",
                    "-fvk-use-dx-layout", "-fvk-t-shift", "1", "0", "-fvk-u-shift", "6", "0",
                    "fixture.hlsl", "-Fo", name + suffix + ".spv")
        for model in ("cs_6_0", "cs_6_5", "cs_6_6"):
            run(dxc, *args, "-T", model, SHADER, "-Fo", model + ".dxil")
        harness = (TOOLS / "test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        harness = harness.replace("LayoutBinding, 7> bindings", "LayoutBinding, 10> bindings").replace(
            "{Kind(1), 6}", "{Kind(1), 9}")
        (here / "harness.inc").write_text(harness)
        run(os.getenv("CXX","c++"), "-std=c++17", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic",
            "-I" + os.getenv("VULKAN_INCLUDE", "/usr/include"), "-I" + str(ROOT / "source"),
            "-I" + tmp, TOOLS / "lod_decision_demand_vulkan.cpp", "-l:libvulkan.so.1", "-o", "check")
        run("./check")


if __name__ == "__main__":
    main()
