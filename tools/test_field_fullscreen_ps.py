"""Strict DXC verification for the native-ready Sphere MRT/late-depth entry.

Set DXC to point at a Microsoft DXC executable. To also run the isolated
software Vulkan graphics fixture, invoke this script with --vulkan (Linux,
Vulkan CPU ICD, headers, loader, C++17, DXC with SPIR-V support required).
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
from xml.etree import ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"
DXC = os.environ.get("DXC", "dxc")


def compile_shader(stage, src, result, *extra):
    subprocess.run([DXC, "-T", f"{stage}_6_0", "-E", "main", "-HV", "2021", "-O3", "-WX", "-Ges",
                    "-I", str(SHADERS), str(SHADERS / src), "-Fo", str(result), *map(str, extra)], check=True)


def run(also_vulkan):
    n = {"m": "http://schemas.microsoft.com/developer/msbuild/2003"}
    project = ET.parse(ROOT / "DirectX12.vcxproj")
    p = "UnifiedFieldSphereGBufferPS.hlsl"
    declared = [entry for entry in project.findall("./m:ItemGroup/m:DxcShader", n)
                if entry.attrib["Include"].split("\\")[-1] == p]
    assert len(declared) == 1
    assert declared[0].findtext("m:ShaderType", namespaces=n) == "Pixel"
    assert declared[0].findtext("m:StrictIEEE", namespaces=n) == "true"
    assert declared[0].findtext("m:OutputName", namespaces=n) == "UnifiedFieldSphereGBufferPS.main"
    targets = (ROOT / "config/msbuild/DxcProjectShaders.targets").read_text(encoding="utf-8-sig")
    runner = (ROOT / "tools/compile_project_shaders.ps1").read_text(encoding="utf-8-sig")
    assert "|%(OutputName)|%(StrictIEEE)" in targets and "$arguments += '-Gis'" in runner
    with tempfile.TemporaryDirectory(prefix="field-fullscreen-ps-") as tmp:
        work = Path(tmp)
        v, p = "postProcessVS.hlsl", "UnifiedFieldSphereGBufferPS.hlsl"
        compile_shader("vs", v, work/"screen.dxil", "-Fc", work/"screen.ll")
        compile_shader("ps", p, work/"sphere.dxil", "-Gis", "-Fc", work/"sphere.ll")
        vertex = (work/"screen.ll").read_text()
        pixel = (work/"sphere.ll").read_text()
        v_out = vertex.split("Output signature:", 1)[1].split("shader hash:", 1)[0]
        p_input = pixel.split("Input signature:", 1)[1].split("Output signature:", 1)[0]
        p_out = pixel.split("Output signature:", 1)[1].split("shader hash:", 1)[0]
        assert "SV_Position" in v_out and re.search(r"SV_Position.*POS.*float.*xy", p_input)
        assert re.findall(r"SV_Target\s+(\d+)\s+\w+", p_out) == list("012345"), p_out
        assert re.search(r"\bSV_Depth\s+0\s+N/A\s+oDepth\s+DEPTH\s+float", p_out), p_out
        assert "DepthLessEqual" not in p_out and "DepthGreaterEqual" not in p_out
        resources = pixel.split("Resource Bindings:", 1)[1].split("ViewId state:", 1)[0]
        bindings = re.findall(r"(?m)^;\s+(\w+)\s+(?:cbuffer|texture|sampler|UAV)\s+.*?\s+([btsu]\d+|cb\d+)\s+\d+\s*$", resources)
        assert bindings == [("UnifiedFieldSpherePass", "cb0"), ("SphereNodes", "t0")], bindings
        assert "Size:   304" in pixel and re.search(r"SphereNodes\s+texture\s+struct\s+r/o", resources)
        depth_mrt = re.search(r"@dx.op.storeOutput.f32\(i32 5, i32 2, i32 0, i8 0, float (%\d+)\)", pixel)
        depth_dsv = re.search(r"@dx.op.storeOutput.f32\(i32 5, i32 6, i32 0, i8 0, float (%\d+)\)", pixel)
        assert depth_mrt and depth_dsv and depth_mrt[1] == depth_dsv[1], "MRT and SV_Depth store different values"
        assert "@dx.op.discard(" in pixel
        print("PASS: strict DXIL, existing fullscreen VS, six MRTs + identical regular SV_Depth, b0/t0 only.")
        if also_vulkan:
            flags = ("-spirv", "-fspv-target-env=vulkan1.2", "-fvk-use-dx-layout", "-fvk-t-shift", "1", "0")
            compile_shader("vs", v, work/"screen.spv", *flags)
            compile_shader("ps", p, work/"sphere.spv", "-Gis", *flags)
            headers = os.environ.get("VULKAN_INCLUDE", "/usr/include")
            exe = work/"raster"
            subprocess.run([os.environ.get("CXX", "c++"), "-I", headers, "-std=c++17", "-O2", "-Wall", "-Wextra",
                            "-Werror", "-pedantic", str(ROOT/"tools/test_field_fullscreen_vulkan.cpp"),
                            "-l:libvulkan.so.1", "-o", str(exe)], check=True)
            subprocess.run([str(exe)], cwd=work, env={**os.environ, "XDG_CACHE_HOME": str(work/"cache")}, check=True)


if __name__ == "__main__":
    run("--vulkan" in sys.argv)
