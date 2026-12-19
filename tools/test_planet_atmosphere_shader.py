"""DXC compile and folded constants for the isolated planet atmosphere frame."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader" / "hlsl"
DXC = os.environ.get("DXC", "dxc")
INCLUDE = '#include "UnifiedPlanetAtmosphereFrame.hlsli"\n'
DYNAMIC = INCLUDE + """
StructuredBuffer<UnifiedPlanetAtmosphereFrame> Frame;
StructuredBuffer<float4> Rays;
RWStructuredBuffer<float4> Output;
[numthreads(1,1,1)]
void main(uint3 id : SV_DispatchThreadID)
{
    UnifiedPlanetAtmosphereMapped mapped;
    float4 v = Rays[id.x];
    uint status = UnifiedAtmosphereMap(Frame[0], v.w, v.xyz, Rays[0].xyz, mapped);
    UnifiedPlanetAtmosphereInterval slice = (UnifiedPlanetAtmosphereInterval)0;
    if (status == UnifiedAtmosphereOk)
        status = UnifiedAtmosphereClip(Frame[0], mapped.View, Rays[0].w, slice);
    Output[id.x] = float4(slice.StartMetres, slice.EndMetres, slice.GroundHit, status);
}
"""


def compile_probe(directory, stem, source, strict):
    path = directory / f"{stem}.hlsl"
    listing = directory / f"{stem}.ll"
    path.write_text(source, encoding="utf-8")
    command = [DXC, "-E", "main", "-HV", "2021", "-T", "cs_6_0", "-O3", "-WX"]
    if strict:
        command.append("-Gis")
    subprocess.run(command + ["-I", str(SHADERS), "-Fo", str(directory / f"{stem}.dxil"),
                              "-Fc", str(listing), str(path)], check=True)
    return listing.read_text(encoding="utf-8")


def literal(value):
    return f"{value:.16e}f"


def main():
    # alt, local unit ray, max world distance, expected status, start/end metres, ground hit
    fixtures = [
        (0.01, (0, -1, 0), 1e4, 0, 0, 0.01, 1),
        (0.01, (0, 7, 0), 16500, 0, 0, 33000, 0),
        (0.01, (1, 0, 0), 2e6, 0, 0, math.sqrt((1e5 - .01) * (2 * 6371000 + .01 + 1e5)), 0),
        (0.0, (1, 0, 0), 2e6, 3, 0, 0, 0),
        (0.0, (0, -1, 0), 2e6, 5, 0, 0, 0),
        (-10.0, (0, 1, 0), 2e6, 4, 0, 0, 0),
        (400000, (0, -1, 0), 1e6, 0, 300000, 400000, 1),
        (400000, (0, -1, 0), 175000, 0, 300000, 350000, 0),
        (400000, (0, -1, 0), 100000, 2, 0, 0, 0),
        (400000, (0, 1, 0), 1e6, 2, 0, 0, 0),
        (1e10, (0, -1, 0), 1e11, 0, 1e10 - 100000, 1e10, 1),
        (1e10, (0.004, -1, 0), 1e11, 2, 0, 0, 0),
        (1e10, (0, 0, 0), 1e9, 6, 0, 0, 0),
        (1e10, (0, -1e-25, 0), 1e9, 6, 0, 0, 0),
        (400000, (6371000 / 6771000, -math.sqrt(1 - (6371000 / 6771000) ** 2), 0), 1e7, 3, 0, 0, 0),
    ]
    source = [INCLUDE, "RWStructuredBuffer<uint4> Output;", "[numthreads(1,1,1)] void main() {"]
    for i, (alt, direction, clip, _, _, _, _) in enumerate(fixtures):
        ray = ", ".join(map(literal, direction))
        source.append(
            "{ UnifiedPlanetAtmosphereFrame f = (UnifiedPlanetAtmosphereFrame)0;"
            " f.GroundRadiusMetres = 6371000.f; f.ThicknessMetres = 100000.f;"
            f" f.Enabled = 1; f.MetresPerWorldUnit = 2.f; f.AltitudeMetres = {literal(alt)};"
            f" UnifiedPlanetAtmosphereInterval ir; uint s=UnifiedAtmosphereClip(f,float3({ray}),{literal(clip)},ir);"
            f" Output[{i}] = uint4(asuint(ir.StartMetres), asuint(ir.EndMetres), ir.GroundHit, s); }}"
        )
    # Legacy branch retains caller-supplied directions, including non-unit.
    # Re-enabled local sky rotates both directions and disallows the old LUT.
    source.append(
        "{ UnifiedPlanetAtmosphereFrame f = (UnifiedPlanetAtmosphereFrame)0;"
        " UnifiedPlanetAtmosphereMapped m; uint s=UnifiedAtmosphereMap(f,-51.f,float3(.2f,-.2f,1.05f),"
        " float3(.3f,.4f,-2.f),m);"
        f" Output[{len(fixtures)}]=uint4(asuint(m.LegacyOrigin.y),asuint(m.View.z),asuint(m.Sun.z),"
        " s == 0 && m.LegacyLutCompatible ? 1 : 0);"
        " f.Enabled=1; f.GroundRadiusMetres=6371000.f; f.ThicknessMetres=100000.f; f.MetresPerWorldUnit=2.f;"
        " f.Up=float3(1,0,0); s=UnifiedAtmosphereMap(f,0,float3(1,0,0),float3(1,0,1),m);"
        f" Output[{len(fixtures) + 1}]=uint4(asuint(m.View.y),asuint(m.Sun.y),asuint(m.LegacyOrigin.y),"
        " s == 0 && !m.LegacyLutCompatible ? 1 : 0); }"
    )
    source.append("}")
    with tempfile.TemporaryDirectory(prefix="planet-atmosphere-") as temp:
        directory = Path(temp)
        for strict in (True, False):
            compile_probe(directory, "dynamic", DYNAMIC, strict)
            listing = compile_probe(directory, "fixtures", "\n".join(source), strict)
            stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", listing)
            assert sorted(int(i) for i, _ in stores) == list(range(len(fixtures) + 2)), "Unfolded atmospheric fixture"
            for raw_i, fields in stores:
                i = int(raw_i)
                ints = [int(x) & 0xffffffff for x in re.findall(r"i32 (.*?)(?:,|$)", fields)]
                start, end, third = struct.unpack("<fff", struct.pack("<III", *ints[:3]))
                if i == len(fixtures):
                    expected_z = struct.unpack("<f", struct.pack("<f", 1.05))[0]
                    assert (start, end, third, ints[-1]) == (6360002., expected_z, -2., 1)
                elif i == len(fixtures) + 1:
                    assert start == 1. and abs(end - math.sqrt(.5)) < 1e-6 and third == 0. and ints[-1] == 1
                else:
                    _, _, _, status, in_m, out_m, hit = fixtures[i]
                    assert ints[-1] == status, (strict, i, ints, status)
                    assert ints[2] == hit, (strict, i, ints[2], hit)
                    assert math.isclose(start, in_m, rel_tol=2e-6, abs_tol=1e-6), (strict, i, start, in_m)
                    assert math.isclose(end, out_m, rel_tol=2e-6, abs_tol=1e-6), (strict, i, end, out_m)
            print(f"planet atmosphere DXC {'strict' if strict else 'default'}: {len(stores)} folded cases; dynamic SM6.0 compiled")


if __name__ == "__main__":
    main()
