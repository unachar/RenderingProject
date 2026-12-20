"""Check continuous cloud lighting at high optical depths. Set DXC or put dxc on PATH."""

import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


SHADERS = Path(__file__).resolve().parents[1] / "shader/hlsl"


def function(source, name):
    start = source.index("float " + name + "(")
    end = source.index("\n}", start) + 2
    # A homogeneous medium lets DXC evaluate the production loops at compile time.
    return source[start:end].replace("[loop]", "[unroll]")


def test_cloud_sun_depth_continuity():
    medium = (SHADERS / "CloudMedium.hlsli").read_text(encoding="utf-8-sig")
    common = (SHADERS / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    # Include either side of the old threshold (48) and the grid's storage limit (256).
    # The fallback path travels three times as far through this same medium.
    depths = (0, .25, 15.999, 16.001, 23.999, 24.001, 47.999, 48.001, 80, 85.333, 85.334, 255.999, 256.001, 300)
    cases = [(near, far) for near in depths for far in (0, 32, 256)]
    probe = """
static const uint4 CloudQuality = uint4(170, 16, 0, 1);
#define CLOUD_SUN_NEAR_STEPS CloudQuality.y
static const float4 CloudShape = float4(0, 0, 0, 0.92);
static float CloudSampleFootprint, gridDepth;
bool CloudUsesGaussian() { return false; }
float2 CloudGaussianSpan(float3 p,float3 r,float limit) { return 0; }
float2 CloudGaussianPath(float3 p,float3 r,float2 span) { return 0; }
static float4 CloudTrace;
struct CloudLayerParameters { float4 Layer; };
bool CloudUsesSimulation() { return false; }
CloudLayerParameters GetCloudLayer(uint i) { CloudLayerParameters p; p.Layer=1; return p; }
float2 ClipCloudSimulationAxis(float2 s,float o,float d,float2 bounds,bool vertical) { return s; }
float CloudDensity(float3 p) { return 0.7; }
float CloudRaymarchLayerDensity(float3 p,CloudLayerParameters l,uint i) { return CloudDensity(p); }
float CloudSunOpticalDepth(float3 p, float3 sun, float angle) { return gridDepth; }
uint CloudIntervals(float3 p, float3 ray, float limit, out float2 spans[4])
{
    spans[0] = float2(0,limit);
    spans[1] = spans[2] = spans[3] = 0;
    return 1;
}
"""
    probe += function(medium, "CloudMarchOpticalDepth") + "\n"
    probe += function(medium, "CloudSunOpticalDepthSplit") + "\n"
    probe += function(common, "CloudDiffuseTransmittance") + "\n"
    probe += function(common, "CloudLightScattering") + "\n"
    probe += """
RWStructuredBuffer<uint4> results : register(u0);
uint4 measure(float nearTau, float farTau)
{
    float nearDistance = nearTau / (0.7 * CloudShape.w);
    float3 sun = float3(0, 1, 0);
    gridDepth = farTau;
    CloudTrace = float4(3 * nearDistance, 0, 0, 0);
    float nearDepth;
    float combined = CloudSunOpticalDepthSplit(0, sun, nearDistance, 0.0093, nearDepth);
    float radiance = CloudLightScattering(0.03, combined * 1.01, 0.593, 0.85 / 0.4);
    float fallback = CloudMarchOpticalDepth(0, sun, CloudTrace.x) * CloudShape.w;
    return asuint(float4(nearDepth, combined, radiance, fallback));
}
[numthreads(1,1,1)] void main() {
"""
    probe += "".join(f"results[{i}] = measure({near}, {far});\n" for i, (near, far) in enumerate(cases)) + "}"
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        (path / "probe.hlsl").write_text(probe, encoding="utf-8")
        subprocess.run([os.environ.get("DXC", "dxc"), "-T", "cs_6_0", "-E", "main", "-HV", "2018", "-O3",
                        "-Fo", path / "probe.dxil", "-Fc", path / "probe.ll", path / "probe.hlsl"], check=True)
        asm = (path / "probe.ll").read_text(encoding="utf-8")
    stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    assert sorted(int(i) for i, _ in stores) == list(range(len(cases)))
    for index, values in stores:
        bits = [int(v) for v in re.findall(r"i32 (\d+)", values)]
        actual = struct.unpack("4f", struct.pack("4I", *bits))
        near, far = cases[int(index)]
        tau = (near + far) * 1.01
        direct = math.exp(-tau)
        diffuse = 1 / (1 + .75 * (1 - .593) * tau) - direct
        expected = (near, near + far, .03 * direct + diffuse * (.85 / .4) / math.pi, min(3 * near, 256))
        assert all(math.isclose(a, b, rel_tol=2e-5) for a, b in zip(actual, expected)), (near, far, actual, expected)
    print(f"PASS: {len(cases)} near/far, multiple scattering and direct-march cases")


if __name__ == "__main__":
    test_cloud_sun_depth_continuity()
