"""Fold the production cloud sky/ground and upper-density quadratures against analytic integrals."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


SHADERS = Path(__file__).resolve().parents[1] / "shader/hlsl"
STUBS = """
static float4 SkyParameters, CloudLayer;
static const float4 AtmosphereCamera = 0;
static const float kLutGroundRadius = 6360000, kLutAtmosphereRadius = 6460000;
static bool validLut;
static uint polynomial;
float3 probeSky(float3 dir, float3 sun)
{
    float c = dot(dir, sun);
    return float3(1 + c*c, 1 - dir.y, dir.y*dir.y);
}
bool SampleSkyViewLut(float3 dir, float3 sun, float height, out float3 sky, out float3 trans)
{
    sky = probeSky(dir, sun); trans = 1; return validLut;
}
float2 SkySphereIntersection(float3 origin, float3 dir, float radius) { return 1; }
void MarchPhysicalSky(float3 dir, float3 origin, float3 sun, float distance, int vs, int ss,
                      out float3 sky, out float3 trans)
{
    sky = probeSky(dir, sun); trans = 1;
}
float CloudDensityLod(float3 p, bool detail)
{
    float x = (p.y - 7) / 90;
    return polynomial == 0 ? 1 : polynomial == 1 ? x : polynomial == 2 ? x*x : x*x*x;
}
RWStructuredBuffer<uint4> Out : register(u0);
"""


def test_cloud_sky_moments():
    source = (SHADERS / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    begin = source.index("void CloudUpperSkyMoments(")
    helper = source[begin:source.index("\n}", begin) + 2]
    atmosphere = (SHADERS / "AtmosphereLutCommon.hlsli").read_text(encoding="utf-8-sig")
    tap_start = atmosphere.index("static const float4 kCloudSkyTaps[")
    taps = atmosphere[tap_start:atmosphere.index(";", tap_start) + 1]
    ground = source[source.index("const float groundAlbedo"):source.index(";", source.index("const float3 groundRadiance")) + 1]
    top = source[source.index("float aboveDensity ="):source.index(";", source.index("float aboveDensity =")) + 1]
    assert "CloudUpperSkyMoments(sunDirection, skyRadiance, skyIrradianceOverPi)" in source
    assert "aboveDensity * aboveDistance" in source
    hlsl = [STUBS, taps, helper, "[numthreads(1,1,1)] void main() {"]
    expected = []
    for elevation in (-90, -7, 0, 15, 52, 90):
        y = math.sin(math.radians(elevation))
        for azimuth in (0, 31, 113):
            az = math.radians(azimuth)
            radius = math.cos(math.radians(elevation))
            sun = (radius*math.cos(az), y, radius*math.sin(az))
            for scale, lut, coverage in ((0, True, 0), (.8, True, .5), (.8, False, 1), (2, False, 0)):
                idx, degree = len(expected), len(expected)//3 % 4
                hlsl += ["{", f"float3 sunDirection=float3{sun}; SkyParameters.z={scale};",
                         f"validLut={str(lut).lower()}; CloudLayer.z={coverage}; polynomial={degree};",
                         "float3 skyRadiance, skyIrradianceOverPi;",
                         "CloudUpperSkyMoments(sunDirection, skyRadiance, skyIrradianceOverPi);",
                         "float3 sunRadiance=float3(.5,1,2), solarBottom=sunRadiance*10;",
                         "float3 position=float3(3,7,-5); float aboveDistance=90;", top, ground]
                for j, var in enumerate(("skyRadiance", "skyIrradianceOverPi", "groundRadiance")):
                    hlsl.append(f"Out[{idx+j}]=asuint(float4({var},aboveDensity));")
                hlsl.append("}")
                # Isotropic-scattering upper hemisphere mean vs Lambertian irradiance/pi.
                # Integral of Rayleigh 1+(dir.sun)^2, of a horizon gradient, and of cos^2(zenith).
                mean = (4/3, 1/2, 1/3)
                cosine = (1+(1+y*y)/4, 1/3, 1/2)
                ground_light = tuple(.15*(scale*v + d*max(0, y)*(1-coverage)/math.pi)
                                     for v, d in zip(cosine, (.5, 1., 2.)))
                expected += [(*[scale*v for v in values], 1/(degree+1)) for values in (mean, cosine)]
                expected.append((*ground_light, 1/(degree+1)))
    with tempfile.TemporaryDirectory() as folder:
        p = Path(folder)
        (p / "probe.hlsl").write_text("\n".join(hlsl + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC", "dxc"), "-T", "cs_6_0", "-E", "main", "-O3", "-WX",
                        "-Fo", p/"probe.dxil", "-Fc", p/"probe.ll", p/"probe.hlsl"], check=True)
        asm = (p/"probe.ll").read_text(encoding="utf-8")
    rows = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    assert sorted(int(i) for i, _ in rows) == list(range(len(expected)))
    worst = 0
    for row, fields in rows:
        words = [int(v) & 0xffffffff for v in re.findall(r"i32 (-?\d+)", fields)]
        values = struct.unpack("<4f", struct.pack("<4I", *words))
        error = max(abs(a-b) for a,b in zip(values, expected[int(row)]))
        assert error < 1e-6, (row, values, expected[int(row)])
        worst = max(worst, error)
    print(f"PASS: {len(rows)*4} folded cloud sky/ground/density values; max error {worst:.3g}")


if __name__ == "__main__":
    test_cloud_sky_moments()
