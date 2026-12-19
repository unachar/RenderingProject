"""DXC compilation of packed/Texture3D samples and folded metre coordinate tests."""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
DXC = os.environ.get("DXC", "dxc")
DYNAMIC = ROOT / "tools" / "test_field_optical_texture_shader.hlsl"
FIXED = """
#include "UnifiedFieldOpticalTexture.hlsli"
RWStructuredBuffer<uint4> Results;
[numthreads(1,1,1)]
void CoordinateFixture()
{
    float3 n, uv;
    bool ok = UnifiedOpticalCoordinates(float3(-8,-4,-2),float3(-8,-4,-2),float3(8,4,2),uint3(5,5,5),n,uv);
    Results[0] = uint4(asuint(uv),ok);
    ok = UnifiedOpticalCoordinates(float3(8,4,2),float3(-8,-4,-2),float3(8,4,2),uint3(5,5,5),n,uv);
    Results[1] = uint4(asuint(uv),ok);
    ok = UnifiedOpticalCoordinates(float3(-4,0,0),float3(-8,-4,-2),float3(8,4,2),uint3(5,5,5),n,uv);
    Results[2] = uint4(asuint(uv),ok);
    ok = UnifiedOpticalCoordinates(float3(8.01,0,0),float3(-8,-4,-2),float3(8,4,2),uint3(5,5,5),n,uv);
    Results[3] = uint4(asuint(uv),ok);
    ok = UnifiedOpticalCoordinates(float3(0,asfloat(0x7fc00000u),0),float3(-8,-4,-2),float3(8,4,2),uint3(5,5,5),n,uv);
    Results[4] = uint4(asuint(uv),ok);
    ok = UnifiedOpticalCoordinates(float3(0,0,0),float3(-8,-4,-2),float3(8,4,2),uint3(65,5,5),n,uv);
    Results[5] = uint4(asuint(uv),ok);
    Results[6] = asuint(UnifiedOpticalAddToFroxel(float4(.25,.5,.75,.125),float4(4,1,3,0)));
    Results[7] = asuint(UnifiedOpticalAddToFroxel(float4(.25,.5,.75,.125),float4(0,0,0,1)));
}
"""


def check():
    with tempfile.TemporaryDirectory(prefix="field-optical-dxc-") as scratch:
        folder = Path(scratch)
        fixed = folder / "fixture.hlsl"
        fixed.write_text(FIXED, encoding="utf-8")
        listing = folder / "fixture.ll"
        output = folder / "check.dxil"
        for strict in (True, False):
            base = [DXC, "-HV", "2021", "-T", "cs_6_0", "-O3", "-WX", "-I", str(ROOT / "shader" / "hlsl")]
            if strict:
                base += ["-Gis"]
            for e in ("ProbePacked", "ProbeTexture"):
                subprocess.run(base + ["-E", e, "-Fo", str(output), str(DYNAMIC)], check=True)
            subprocess.run(base + ["-E", "CoordinateFixture", "-Fo", str(output), "-Fc", str(listing), str(fixed)], check=True)
            stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)",
                                listing.read_text(encoding="utf-8"))
            assert sorted(int(i) for i, _ in stores) == list(range(8))
            for i, fields in stores:
                row = int(i)
                values = [int(v) & 0xffffffff for v in re.findall(r"i32 (.*?)(?:,|$)", fields)]
                xyz = struct.unpack("<fff", struct.pack("<III", *values[:3]))
                if row < 6:
                    expected = [(0.1, 0.1, 0.1), (0.9, 0.9, 0.9), (0.3, 0.5, 0.5)][row] if row < 3 else (0, 0, 0)
                    assert all(abs(a - b) < 1e-7 for a, b in zip(xyz, expected)), (row, xyz)
                    assert values[3] == (1 if row < 3 else 0), (row, values)
                else:
                    xyz = struct.unpack("<ffff", struct.pack("<IIII", *values))
                    assert xyz == ((4.25, 1.5, 3.75, .125) if row == 6 else (.25, .5, .75, 1.125)), xyz
            print("optical texture DXC {}: 8 folded checks; Texture3D and packed dynamic entry points compiled".format(
                "strict" if strict else "default"))


if __name__ == "__main__":
    check()
