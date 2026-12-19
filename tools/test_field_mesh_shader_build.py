"""Build every field mesh shader from the project's declared DXC metadata.

Run from any directory: DXC=/path/to/dxc python3 tools/test_field_mesh_shader_build.py
This checks the manifest contract and DXIL output, not MSBuild or a Windows GPU.
"""
import os
from pathlib import Path, PureWindowsPath
import shutil
import subprocess
import tempfile
from xml.etree import ElementTree as ET


ROOT = Path(__file__).resolve().parents[1]
NS = {"p": "http://schemas.microsoft.com/developer/msbuild/2003"}
PROGRAMS = {
    "UnifiedFieldMeshClassifyCS": ("main",),
    "UnifiedFieldMeshScanCS": ("ScanCells", "ScanBlockSums", "ScatterOffsets"),
    "UnifiedFieldMeshEmitCS": ("ValidateReservations", "EmitMesh"),
    "UnifiedFieldMeshCompactCS": ("ValidateCompaction", "CompactMesh"),
}


def main():
    dxc = shutil.which(os.environ.get("DXC", "dxc"))
    if not dxc:
        raise SystemExit("Microsoft DXC not found; supply DXC=/path/to/dxc.")
    defaults = ET.parse(ROOT / "config/msbuild/DxcProjectShaders.targets").find(
        "./p:ItemDefinitionGroup/p:DxcShader", NS)
    project = ET.parse(ROOT / "DirectX12.vcxproj")
    seen = set()
    all_outputs = {}
    with tempfile.TemporaryDirectory(prefix="field-mesh-project-dxil-") as temp:
        scratch = Path(temp)
        for item in project.findall("./p:ItemGroup/p:DxcShader", NS):
            path = PureWindowsPath(item.attrib["Include"])
            filename = path.stem

            def metadata(tag):
                value = item.findtext(f"p:{tag}", None, NS)
                if value is None:
                    value = defaults.findtext(f"p:{tag}", "", NS)
                return value.replace("%(Filename)", filename)

            output = metadata("OutputName")
            all_outputs[output.casefold()] = all_outputs.get(output.casefold(), 0) + 1
            if filename not in PROGRAMS:
                continue
            entry = metadata("EntryPointName")
            key = (filename, entry)
            expected = filename if entry == "main" else f"{filename}.{entry}"
            if (key in seen or entry not in PROGRAMS[filename] or output != expected
                    or metadata("ShaderType") != "Compute" or metadata("ShaderModel") != "6_0"
                    or metadata("HlslVersion") != "2021" or metadata("PreprocessorDefinitions")):
                raise RuntimeError(f"Invalid scalar DXC manifest entry: {key}")
            seen.add(key)
            source = ROOT.joinpath(*path.parts)
            artifact = scratch / f"{output}.cso"
            subprocess.run([dxc, "-nologo", "-T", "cs_6_0", "-E", entry, "-HV", "2021",
                            "-O3", "-WX", "-Fo", artifact, source],
                           cwd=source.parent, check=True, timeout=60)
            if artifact.read_bytes()[:4] != b"DXBC":
                raise RuntimeError(f"Invalid DXIL container: {output}")
        expect = {(file, entry) for file, entries in PROGRAMS.items() for entry in entries}
        if seen != expect:
            raise RuntimeError(f"Missing project entries: {expect - seen}")
        for file, entry in sorted(seen):
            output = file if entry == "main" else f"{file}.{entry}"
            if all_outputs[output.casefold()] != 1:
                raise RuntimeError(f"Collision in project output: {output}")
    print(f"Field mesh project bindings: {len(seen)} distinct DXIL programs built. No MSBuild or GPU run.")


if __name__ == "__main__":
    main()
