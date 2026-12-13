"""Regression for GPU-sized VG material bin dispatches. No physical GPU required.
From a VS x64 developer shell: python tools/test_vg_indirect_bins.py
"""
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]


def test_indirect_bins():
    targets = ET.parse(ROOT / "config/msbuild/Directory.Build.targets")
    target = targets.find(".//{*}Target[@Name='CompileVirtualGeometryShadersVirtualGeometryBinsResetCS']")
    assert "VirtualGeometryBinsResetCS.cso" in target.get("Outputs")
    assert "VirtualGeometryBinsResetIndirectCS.cso" in target.get("Outputs")
    assert any("-E ResetIndirect" in node.get("Command") for node in target.findall("{*}Exec"))
    cpp = (ROOT / "source/virtualgeometry/virtualgeometrybinning.cpp").read_text(encoding="utf-8")
    assert 'ReadEnvironmentFlagOnce("DX12_VG_INDIRECT_BIN_DISPATCH")' in cpp
    assert "if (!requested)" in cpp and "if (dispatchBuffer)" in cpp
    assert "b.Read(count, D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE)" in cpp
    assert ".Write(dispatchArgs, D3D12_RESOURCE_STATE_UNORDERED_ACCESS)" in cpp
    assert cpp.count("b.Read(dispatchArgs, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT)") == 2
    assert "resource.InitialState = frame.DispatchState" in cpp and "frame.DispatchState = resource.FinalState" in cpp
    assert "SetComputeRootUnorderedAccessView(4, dispatchBuffer->GetGPUVirtualAddress())" in cpp
    assert "D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;" in cpp and cpp.count("dispatchClusters(list);") == 2
    assert "state.ResetIndirect && state.DispatchSignature && !frame.TriedDispatchAllocation" in cpp
    shader = ROOT / "shader/hlsl/VirtualGeometryBinningCS.hlsl"
    props = ET.parse(ROOT / "config/msbuild/Directory.Build.props")
    version = props.findtext(".//{*}DirectXShaderCompilerPackageVersion")
    dxc = ROOT / f"packages/Microsoft.Direct3D.DXC.{version}/build/native/bin/x64/dxc.exe"
    with tempfile.TemporaryDirectory(prefix="vg_indirect_") as tmp:
        work = Path(tmp)
        for entry in ("Reset", "ResetIndirect", "Count", "Prefix", "Scatter"):
            subprocess.run([dxc, "-T", "cs_6_5", "-E", entry, "-O3", "-Fo", f"{entry}.cso", shader],
                           cwd=work, check=True)
        subprocess.run(["cl", "/nologo", "/std:c++20", "/EHsc", "/O2", ROOT / "tools/vg_indirect_bins_warp_test.cpp",
                        "/link", "d3d12.lib", "dxgi.lib"], cwd=work, check=True)
        subprocess.run([work / "vg_indirect_bins_warp_test.exe"], cwd=work, check=True)


if __name__ == "__main__":
    test_indirect_bins()
