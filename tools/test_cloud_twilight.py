"""Verify the selected automatic Sun's cloud-only extraterrestrial irradiance."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"


def function(source, signature):
    start = source.index(signature)
    return source[start : source.index("\n}", start) + 2]


def channels(words):
    return struct.unpack("<4f", struct.pack("<4I", *(word & 0xffffffff for word in words)))


def smooth(lo, hi, value):
    t = min(1, max(0, (value-lo)/(hi-lo)))
    return t*t*(3-2*t)


def test_cloud_twilight():
    common = (SHADERS / "CloudCommon.hlsli").read_text(encoding="utf-8-sig")
    lighting = (ROOT / "source/rendering/lightingresources.cpp").read_text(encoding="utf-8-sig")
    assert "physicalHeights && SkyParameters.x > 0.5 && sunIndex >= 0 && SkySunToaIrradiance.w > 0.5" in common
    assert "sunRadiance * (saturate(sunDirection.y) * sunlitGround / 3.14159265)" in common
    chosen = re.search(r"(?s)if \(!suns.empty\(\) && candidate.Entity == \*suns.begin\(\).*?(?=constants.LightPositionTypes)", lighting).group()
    assert all(s in chosen for s in ("light.Type == LightType::Directional", "light.RenderMode == LightRenderMode::Physical",
                                    "cycle.AutomaticLighting && sun.SyncDirectionalLight", "max(cycle.DayIntensity, 0.0f)"))
    assert "offsetof(LightConstants, SkySunToaIrradiance) == 30864" in lighting
    hlsl = [
        '#include "CloudCommon.hlsli"',
        'RWStructuredBuffer<uint4> Out : register(u0);',
        '[numthreads(1,1,1)] void main(){',
    ]
    # Actual transmission inputs will be static to let DXC preserve real arithmetic and fold the probes.
    params = (SHADERS / "common.hlsl").read_text(encoding="utf-8-sig")
    params = params.replace("float4 AtmosphereParams0;", "float4 UnusedAtmosphereParams0;")
    params = params.replace("float4 AtmosphereParams1;", "float4 UnusedAtmosphereParams1;")
    params = ("static const float4 AtmosphereParams0=float4(1,.42,.075,.36);\n"
              "static const float4 AtmosphereParams1=float4(.18,.22,.76,.03);\n" + params)
    cases = []
    for degrees in (-6, -5, -4.75, -3, -2, -1.5, -.2665, -.2664, -.001, 0, .001, .2664, .2665, 5, 90):
        y, x = math.sin(math.radians(degrees)), math.cos(math.radians(degrees))
        strength = 3 * 1.35
        day, neutral = smooth(-.08, .16, y), smooth(0, .65, y)
        power = strength*day*max(.05,y)**.35
        rgb = tuple(power*c for c in (1, .38+.57*neutral, .12+.73*neutral))
        for altitude in (0, 1000, 8000, 12000, 23000):
            index = len(cases)*3
            cases.append((degrees, altitude, rgb))
            hlsl += [
                "{",
                f"float3 sun=float3({x},{y},0), ground=float3{rgb};",
                f"float h={altitude};",
                "float f=CloudSunDiscFraction(h,sun.y);",
                "float hh=min(max(h,CloudSolarTangentAltitude(sun.y)),kLutAtmosphereRadius-kLutGroundRadius);",
                "float3 old0,old1,new0,new1,z0,z1;",
                "CloudSolarBoundaryRadiance(hh.xx,sun,ground,0,false,old0,old1);",
                f"CloudSolarBoundaryRadiance(hh.xx,sun,ground,{1.1*strength},true,new0,new1);",
                "CloudSolarBoundaryRadiance(hh.xx,sun,ground,0,true,z0,z1);",
                "float3 oldReference=ground*CelestialAtmosphereTransmission(hh,sun)/max(CelestialAtmosphereTransmission(0,sun),0.02);",
                f"Out[{index}]=asuint(float4(f*new1, f));",
                f"Out[{index+1}]=asuint(float4(f*old1, all(old0==oldReference) && all(old1==oldReference) ? 1.0 : 0.0));",
                f"Out[{index+2}]=asuint(float4(f*z1, CloudSunDiscFraction(0,sun.y)));",
                "}",
            ]
    with tempfile.TemporaryDirectory() as directory:
        tmp = Path(directory)
        (tmp/"common.hlsl").write_text(params, encoding="utf-8")
        (tmp/"CloudCommon.hlsli").write_text(common, encoding="utf-8")
        (tmp/"probe.hlsl").write_text("\n".join(hlsl + ["}"]), encoding="utf-8")
        subprocess.run([os.environ.get("DXC","dxc"), "-T","cs_6_0", "-E","main", "-HV","2021", "-O3","-WX",
                        "-I", SHADERS, "-Fo", tmp/"probe.dxil", "-Fc", tmp/"probe.ll", tmp/"probe.hlsl"], check=True)
        asm = (tmp/"probe.ll").read_text(encoding="utf-8")
    rows = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm)
    result = {int(i):channels([int(n) for n in re.findall(r"i32 (-?\d+)", fields)]) for i,fields in rows}
    assert len(result) == len(cases)*3, len(result)
    observations = {}
    for i,(degrees,altitude,rgb) in enumerate(cases):
        physical, legacy, disabled = (result[3*i+n] for n in (0,1,2))
        assert all(math.isfinite(v) and v>=0 for v in physical+legacy+disabled)
        assert legacy[3] == 1 and disabled[:3] == (0.,0.,0.), (degrees, altitude, legacy, disabled)
        if degrees <= -1.5:
            assert disabled[3] == 0
        if degrees <= -1.5 and altitude <= 1000 or degrees == -6:
            assert physical == (0.,0.,0.,0.), (degrees, altitude, physical)
        if degrees == -4.75 and altitude == 23000:
            assert legacy[:3] == (0.,0.,0.) and physical[0] > 0.005, (legacy,physical)
        observations[degrees,altitude] = physical
    mid = observations[-3,8000]
    high = observations[-3,12000]
    assert 0 < mid[3] < 0.5 and high[3] == 1
    assert high[0] > high[1] > high[2] > 0 and high[0] > 100*mid[0]
    for degree0,degree1 in ((-.2665,-.2664),(-.001,0),(0,.001),(.2664,.2665)):
        for alt in (0,1000,8000,12000):
            c0,c1 = observations[degree0,alt],observations[degree1,alt]
            assert abs(c0[0]-c1[0]) < .005, (degree0,degree1,alt,c0,c1)
    print(f"PASS: {len(cases)} Twilight samples ({len(rows)*4} HLSL output values); altitude, warm filtering, "
          "legacy parity, disabled Sun and horizon continuity")
    print(f"-3° at 8 km (RGB, disc) {mid}; at 12 km {high}; -4.75° at 23 km {observations[-4.75,23000]}")


if __name__ == "__main__":
    test_cloud_twilight()
