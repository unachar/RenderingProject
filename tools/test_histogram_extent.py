"""Run from an x64 MSVC developer prompt: python tools/test_histogram_extent.py."""
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
header = (root / "source/rendering/advancedeffects.h").read_text(encoding="utf-8-sig")
start = header.index("    static constexpr UINT HistogramGroups(")
groups = header[start:header.index("\n    }", start) + 6]

# Isolate the real three exposure kernels from the unrelated raytracing declarations.
# Keep their t6/u4/u5 bindings, and provide a compact b0 for the inputs they read.
shader = (root / "shader/hlsl/AdvancedEffectsCS.hlsl").read_text(encoding="utf-8-sig")
bindings = "\n".join(line for line in shader.splitlines() if line.startswith((
    "static const uint kHistogramBins =", "Texture2D<float4> PostA :",
    "RWStructuredBuffer<uint> Histogram :", "RWStructuredBuffer<float> ExposureState :")))
kernels = shader[shader.index("groupshared uint SharedHistogram["):shader.index("float CurrentExposure(")]
probe = bindings + """
cbuffer TestParams : register(b0) {
    uint4 Extent;
    float4 LocalExposureParams;
    float4 ExposureParams;
    float4 ExposureLimits;
    float4 CameraPosition;
    float4 FogAmbientColor;
};
""" + kernels

with tempfile.TemporaryDirectory() as tmp:
    folder = Path(tmp)
    (folder / "histogram_groups.inl").write_text(groups, encoding="utf-8")
    (folder / "histogram.hlsl").write_text(probe, encoding="utf-8")
    (folder / "LocalExposure.hlsli").write_bytes((root / "shader/hlsl/LocalExposure.hlsli").read_bytes())
    subprocess.run(["cl", "/nologo", "/utf-8", "/std:c++20", "/EHsc", f"/I{folder}",
                    root / "tools/histogram_extent_warp.cpp", "d3d11.lib", "d3dcompiler.lib"], cwd=folder, check=True)
    subprocess.run([folder / "histogram_extent_warp.exe"], cwd=folder, check=True)
