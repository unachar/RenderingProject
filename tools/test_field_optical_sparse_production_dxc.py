#!/usr/bin/env python3
"""Verify SparseV1's reflected production ABI and legacy build isolation using DXC."""
import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
DENSE = "shader/hlsl/UnifiedFieldOpticalFroxelPreviewCS.hlsl"
SPARSE = "shader/hlsl/UnifiedFieldOpticalFroxelPreviewSparseCS.hlsl"


def run(dxc, *args):
    return subprocess.check_output([dxc, *map(str, args)], cwd=ROOT, text=True,
                                   stderr=subprocess.STDOUT)


def compile_shader(dxc, entry, path, out, strict, ieee=False):
    options = ["-nologo", "-T", "cs_6_0", "-E", entry, "-HV", "2021", "-O3"]
    if strict:
        options += ["-WX", "-Ges"]
    if ieee:
        options += ["-Gis"]
    run(dxc, *options, path, "-Fo", out)
    assert out.read_bytes().startswith(b"DXBC")
    return run(dxc, "-dumpbin", out)


def require(pattern, text):
    if not re.search(pattern, text, re.MULTILINE):
        raise AssertionError(f"missing DXIL reflection: {pattern}")


def main():
    dxc = os.environ.get("DXC") or shutil.which("dxc")
    if not dxc:
        raise SystemExit("Set DXC or make the DirectX Shader Compiler available on PATH.")
    with tempfile.TemporaryDirectory(prefix="field-optical-sparse-v1-") as directory:
        tmp = Path(directory)
        old_source = (ROOT / DENSE).read_bytes()
        before, strict_before = tmp / "legacy.cso", tmp / "legacy-strict.cso"
        sparse = tmp / "sparse-v1.cso"
        old = compile_shader(dxc, "Preview", DENSE, before, False)
        compile_shader(dxc, "Preview", DENSE, strict_before, True)
        new = compile_shader(dxc, "SparseV1", SPARSE, sparse, True, ieee=True)
        assert (ROOT / DENSE).read_bytes() == old_source
        for strict, original in [(False, before), (True, strict_before)]:
            repeated = tmp / f"legacy-{strict}-repeat.cso"
            compile_shader(dxc, "Preview", DENSE, repeated, strict)
            assert repeated.read_bytes() == original.read_bytes(), "legacy DXIL bytes changed"
        require(r"EntryFunctionName:\s+Preview\b", old)
        require(r"EntryFunctionName:\s+SparseV1\b", new)
        require(r"UnifiedOpticalSparseV1Proof;\s+;\s+Offset:\s+0\s+Size:\s+80\b", new)
        require(r"UnifiedOpticalSparseV1Proof\s+cbuffer.*\bcb1\s+1\b", new)
        assert "UnifiedOpticalSparseV1Proof" not in old and not re.search(r"\bcb1\b", old)
        for i, member in enumerate(["SparseV1ShapeTag", "SparseV1Mask0", "SparseV1Mask1", "SparseV1Mask2", "SparseV1Mask3"]):
            require(rf"\b{member};\s+;\s+Offset:\s+{16*i}\b", new)
        for dump in [old, new]:
            require(r"NumThreads=\(64,1,1\)", dump)
            require(r"UnifiedOpticalPreviewParams;\s+;\s+Offset:\s+0\s+Size:\s+128\b", dump)
            require(r"UnifiedOpticalPreviewParams\s+cbuffer.*\bcb0\s+1\b", dump)
            require(r"PreviewAuthored\s+texture\s+f32\s+3d.*\bt0\s+1\b", dump)
            require(r"PreviewLinearClamp\s+sampler.*\bs0\s+1\b", dump)
            require(r"PreviewOutput\s+UAV\s+f32\s+2d.*\bu0\s+1\b", dump)
            require(r"\bSampleLevel\(srv,sampler,.*offset2,LOD\)", dump)
        print("SparseV1 real DXIL (-Gis): unchanged legacy 128-byte b0 and bytes, separate 80-byte b1, no new texture descriptors.")


if __name__ == "__main__":
    main()
