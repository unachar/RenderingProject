"""Check the custom x64 shader targets against DXC -M (installed package or DXC on PATH)."""
import ntpath
from pathlib import Path
import shlex
import shutil
import subprocess
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "config/msbuild"
SOURCES = {
    "DlssPrepareCS.hlsl", "RaytracingCS.hlsl", "ClusterCullingCS.hlsl", "MeshletCullingCS.hlsl",
    "BuildMeshDispatchCS.hlsl", "VelocityGeometryPS.hlsl", "ShadowCacheCopy.hlsl",
    "VirtualGeometryTraversalCS.hlsl", "VirtualGeometryBinningCS.hlsl",
}


def test_shader_build_inputs():
    version = ET.parse(BUILD / "Directory.Build.props").findtext(".//{*}DirectXShaderCompilerPackageVersion")
    package = ROOT / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
    dxc = package if package.is_file() else shutil.which("dxc")
    assert dxc, "Restore the DXC package or put dxc on PATH"
    targets = ET.parse(BUILD / "Directory.Build.targets")
    have_nrd = (ROOT / "External/NRD/sdk/Shaders/NRDConfig.hlsli").is_file()
    checked, nrd = 0, 0
    for target in targets.findall("{*}Target"):
        for job in target.findall("{*}Exec"):
            args = [a.strip('"') for a in shlex.split(job.get("Command"), posix=False)]
            if "-Fo" not in args or ntpath.basename(args[-1]) not in SOURCES:
                continue
            name = target.get("Name")
            inputs = target.get("Inputs")
            for prop in targets.findall("{*}PropertyGroup/*"):
                inputs = inputs.replace("$(" + prop.tag.split("}")[-1] + ")", prop.text)
            declared = {ntpath.normpath(p.replace("$(RenderRoot)", "")) for p in inputs.split(";")}
            if "USE_NRD=1" in args:
                nrd += 1
                # These project headers are shared even when the optional SDK isn't installed.
                for header in ("RayShadowMaterial.hlsli", "PhysicalGlass.hlsli", "ClusterPrimitive.hlsli"):
                    assert ntpath.join("shader", "hlsl", header) in declared, (name, header)
                if not have_nrd:
                    continue

            # Keep the real entry, profile and defines. Use relative paths (including on Windows)
            # so DXC's makefile-style dependency list does not contain the checkout directory.
            source = args[-1].replace("$(RenderRoot)", "").replace("\\", "/")
            command = [dxc, *args[1:args.index("-Fo")], "-M", source]
            deps = subprocess.check_output(command, cwd=ROOT, text=True).split(": ", 1)[1]
            actual = {ntpath.normpath(p) for p in deps.split() if p != "\\"}
            assert ntpath.normpath(source) in actual, (name, deps)
            assert not actual - declared, (name, "missing Inputs", actual - declared)
            if "USE_NRD=1" not in args:
                noise = ntpath.normpath("shader/hlsl/noise.hlsl")
                assert (noise in actual) == (noise in declared), (name, "noise.hlsl dependency")
            checked += 1
    assert nrd == 4 and checked == (25 if have_nrd else 21), (nrd, checked)
    print(f"PASS: DXC dependencies for {checked} jobs; checked ray material inputs on all {nrd} NRD variants")


if __name__ == "__main__":
    test_shader_build_inputs()
