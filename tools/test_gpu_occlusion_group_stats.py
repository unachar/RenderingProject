"""Compare full GPUOcclusionCS dispatches, including visibility, history and all stats.
Uses DXC, Vulkan headers and a CPU ICD. OCCLUSION_BENCH=1 also times plain dispatches.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
SHADERS = ROOT / "shader/hlsl"
SOURCE = SHADERS / "GPUOcclusionCS.hlsl"


def reference(src):
    src=(src.replace("groupshared uint s_PackedGroupStats;", "groupshared uint s_GroupStats[5];")
         .replace("groupIndex == 0u","groupIndex < 5u",1)
         .replace("s_PackedGroupStats = 0u;","s_GroupStats[groupIndex] = 0u;"))
    a=src.index("    // Accumulate the five")
    b=src.index("    GroupMemoryBarrierWithGroupSync();",a)
    original="    uint unused;\n"
    for i,k in enumerate(("localTotal","localFrustumCulled","localFrustumVisible","localTested","localOccluded")):
        original+=f"    if ({k} != 0u) {{ InterlockedAdd(s_GroupStats[{i}],{k},unused); }}\n"
    src=src[:a]+original+src[b:]
    a=src.index("        const uint packed = s_PackedGroupStats;")
    b=src.index("        if (count != 0u)",a)
    return src[:a]+"        const uint count = s_GroupStats[groupIndex];\n"+src[b:]


def instrument(src):
    src=re.sub(r"(?<!\.)InterlockedAdd\(", "++requests; InterlockedAdd(",src)
    a=src.index("    if (groupIndex",src.index("void main("))
    return ("RWStructuredBuffer<uint> TapStats : register(u3);\n"+src[:a]+"    uint requests = 0;\n"
            +src[a:].rstrip()[:-1]+"\n    TapStats[id.x] = requests;\n}\n")


def main():
    src=SOURCE.read_text(encoding="utf-8-sig")
    dxc=os.getenv("DXC","dxc")
    with tempfile.TemporaryDirectory(prefix="gpu-occ-stats-") as td:
        wd=Path(td)
        def run(*args):
            subprocess.run(args,check=True,cwd=wd)
        args=("-WX","-Ges","-O3","-I",str(SHADERS))
        for model in ("cs_6_0","cs_6_5","cs_6_6"):
            for entry in ("main","Reset"):
                run(dxc,*args,"-E",entry,"-T",model,SOURCE,"-Fo","engine.dxil","-Fc","engine.ll")
                if entry=="main":
                    asm=(wd/"engine.ll").read_text()
                    assert len(re.findall(r"atomicrmw add .*addrspace\(3\)",asm))==1
        for name,shader in (("old",reference(src)),("new",src)):
            for count in (False,True):
                (wd/"fixture.hlsl").write_text(instrument(shader) if count else shader)
                run(dxc,*args,"-E","main","-T","cs_6_0","-spirv","-fspv-target-env=vulkan1.2",
                    "-fvk-use-dx-layout","-fvk-t-shift","1","0","-fvk-u-shift","7","0",
                    "fixture.hlsl","-Fo",name+("-count" if count else "")+".spv")
        h=(TOOLS/"test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        for old,new in [
            ("class Harness {","struct Harness {"),("LayoutBinding, 7>","LayoutBinding, 11>"),
            ("return binding == 0 ?", "if (binding == 6) return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;\n        return binding == 0 ?"),
            ("{{Kind(0), 1}, {Kind(1), 6}}","{{Kind(0), 1}, {Kind(1), 9}, {Kind(6), 1}}"),
            ("dp.poolSizeCount = 2;","dp.poolSizeCount = 3;"),
            ("VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;","VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;"),
        ]:
            assert h.count(old)==1,old
            h=h.replace(old,new)
        (wd/"harness.inc").write_text(h)
        run(os.getenv("CXX","c++"),"-std=c++17","-O2","-Wall","-Wextra","-Werror","-pedantic",
            "-I"+os.getenv("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),"-I"+td,
            TOOLS/"gpu_occlusion_group_stats.cpp","-l:libvulkan.so.1","-o","test")
        run("./test")


if __name__=="__main__":
    main()
