"""Check the solar-disc cache layout, limits, and continuity using DXC and production helpers."""
from pathlib import Path
import math
import os
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADER = ROOT / "shader/hlsl"


def run_hlsl(cases):
    lines = ['#include "AtmosphereLutCommon.hlsli"',
             "RWStructuredBuffer<uint4> Out : register(u0);",
             "[numthreads(1, 1, 1)] void main() {"]
    for i, (sun_y, x, height) in enumerate(cases):
        lines += [
            f"float s{i} = {sun_y:.12f}; float x{i}={x:.12f};",
            f"float h{i}=CloudSunDiscAltitude(x{i},s{i});",
            f"Out[{i}] = asuint(float4(CloudSunDiscSunWeight(s{i}),"
            f"CloudSunDiscImmersionWeight(x{i}),CloudSunDiscHorizonImmersion(h{i},s{i}),"
            f"CloudSunDiscInAtmosphere({height:.12f})?1:0));"]
    with tempfile.TemporaryDirectory() as tmp:
        p = Path(tmp)
        (p / "sun.hlsl").write_text("\n".join(lines + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC", "dxc"), "-T", "cs_6_0", "-E", "main", "-O3", "-WX",
                        "-HV", "2021", "-I", SHADER, "-Fo", p / "sun.dxil", "-Fc", p / "sun.ll", p / "sun.hlsl"],
                       check=True)
        asm = (p / "sun.ll").read_text(encoding="utf-8")
    rows = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    assert sorted(int(i) for i, _ in rows) == list(range(len(cases)))
    return [
        struct.unpack("4f", struct.pack("4I", *[int(v) & 0xffffffff for v in re.findall(r"i32 (-?\d+)", row)]))
        for _, row in sorted(rows, key=lambda value: int(value[0]))]


def test_cloud_solar_disc_cache():
    host = (ROOT / "source/rendering/atmospherelut.h").read_text(encoding="utf-8-sig")
    shader = (SHADER / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    kernel = (SHADER / "AtmosphereLutCS.hlsl").read_text(encoding="utf-8-sig")
    assert "kCloudSkyAmbientWidth = 16, kCloudSkyAmbientHeight = 2" in host
    host_build = host[host.index("auto recordCloudSkyAmbient"):host.index("if (reuseSky)", host.index("auto recordCloudSkyAmbient"))]
    assert "Dispatch(1, kCloudSkyAmbientHeight, 1)" in host_build and "D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE" in host_build
    assert "kCloudSkyAmbientWidth, kCloudSkyAmbientHeight" in host
    assert "float2(CloudSkyAltitudeU(altitude), 0.25)" in shader and "float2(u, 0.75)" in shader
    assert "groundSky.a > 0.5" in shader and "useWorldSky && useAutomaticSolar && nearHorizon" in shader
    assert "CloudSunDiscInAtmosphere(h)" in shader and "if (id.y == 1)" in kernel

    sun_radius = .00465
    sunset = [-math.sin(math.radians(5)), -math.sin(math.radians(4)), -sun_radius, 0.0, sun_radius]
    eps = 1.0e-5
    xnodes = [-1., -.98, 1., 3.]
    heights = [-1., 0., 2500., 100000., 100001.]
    angle_cases = [(b + q*eps, .5, 1000.) for b in sunset for q in (-1, 0, 1)]
    immersion_cases = [(-.035, x + d, 10000.) for x in xnodes for d in (-eps, 0., eps)]
    alt_cases = [(-.05, 2., h) for h in heights]
    inverse_cases = [(math.sin(math.radians(e)), x, 1.) for e in (-5., -3., -2., -1., -.5)
                     for x in (-.99, -.5, 0., .5, 1., 2., 3.)]
    result = run_hlsl(angle_cases + immersion_cases + alt_cases + inverse_cases)
    assert all(all(math.isfinite(v) for v in row) for row in result)
    n = len(angle_cases)
    # No step in the contribution at either sun gate, or when the center crosses the horizon.
    for i in range(0, n, 3):
        v = [r[0] for r in result[i:i+3]]
        assert max(v) - min(v) < 2e-5, (i, v)
        assert abs(v[1] - (0 if i in (0, 12) else 1)) < 1e-6, (i, v)
    assert result[0][0] == 0 and result[n-1][0] == 0
    for i, expected in enumerate((0, 1, 1, 0)):
        v = [r[1] for r in result[n+3*i:n+3*i+3]]
        assert abs(v[1] - expected) < 1e-6 and max(v)-min(v) < 1e-6, (i, v)
    k = n+len(immersion_cases)
    assert [r[3] for r in result[k:k+len(alt_cases)]] == [0, 1, 1, 1, 0]
    k += len(alt_cases)
    assert max(abs(case[1]-r[2]) for case, r in zip(inverse_cases, result[k:])) < 1e-4
    print(f"{len(result)} sunset weight/geometry cases and host layout passed")


if __name__ == "__main__":
    test_cloud_solar_disc_cache()
