"""DXC: compile the real TAA PS and prove the motion tap uses the closest depth texel's centre.

The reference evaluates the ideal normalized texel centre with rational arithmetic, including
edge and odd-extent ties. The folded UAV store must be constant zero; no GPU timing is implied.
"""
from fractions import Fraction
from pathlib import Path
import os
import random
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TAA = ROOT / "shader/hlsl/TAA_BlendPS.hlsl"


def test_scaled_taa_velocity():
    dxc = os.environ.get("DXC", "dxc")
    ps = TAA.read_text(encoding="utf-8-sig")
    helper = ps[ps.index("int2 TaaVelocityPixel("):ps.index("float4 main(")]
    assert "TaaVelocityPixel(closestPixel, uint2(maxPixel + 1), velocityExtent)" in ps
    assert "VelocityBuffer.Load(int3(velocityPixel, 0)).ba" in ps
    rng = random.Random(38520)
    checks = []
    old_oob = 0
    old_wrong_in_bounds = 0
    for w,h,iw,ih in [(1,1,1,1), (19,11,19,11), (17,11,9,11), (17,11,17,7), (17,11,9,7),
                      (1920,1080,1280,720), (1919,1079,683,383), (16384,9001,12001,8999),
                      (16384,16384,16384,16384), (143,2,1,1), (2,139,1,64)]:
        points = {(x,y) for x in {0,w//2,w-1} for y in {0,h//2,h-1}}
        points.update((rng.randrange(w),rng.randrange(h)) for _ in range(96))
        for x,y in sorted(points):
            u = int((x + Fraction(1,2)) / w * iw)
            v = int((y + Fraction(1,2)) / h * ih)
            assert 0 <= u < iw and 0 <= v < ih
            old_oob += x >= iw or y >= ih
            old_wrong_in_bounds += x < iw and y < ih and (x,y) != (u,v)
            checks.append(f"bad += any(TaaVelocityPixel(int2({x},{y}),uint2({w},{h}),uint2({iw},{ih})) != int2({u},{v}));")
    with tempfile.TemporaryDirectory() as tmp:
        wd = Path(tmp)
        def run(*args):
            subprocess.run([dxc, "-E", "main", "-WX", "-O3", "-Ges", *args], cwd=wd, check=True)
        for profile in ["ps_6_0", "ps_6_5"]:
            run("-T", profile, "-Fo", "taa.dxil", TAA)
        src = wd / "remap.hlsl"
        src.write_text(helper + "\nRWStructuredBuffer<uint> Out: register(u0);\n"
                       "[numthreads(1,1,1)] void main() {uint bad=0;\n" + "\n".join(checks) + "\nOut[0]=bad;}\n")
        run("-T", "cs_6_0", "-Fo", "probe.dxil", "-Fc", "probe.asm", src)
        asm = (wd / "probe.asm").read_text()
        stores = [line for line in asm.splitlines() if "call void @dx.op.bufferStore.i32(" in line]
        assert len(stores) == 1 and re.search(r"i32 0, i32 undef, i32 undef, i32 undef, i8 1\)", stores[0]), stores
    print(f"TAA PS 6.0/6.5 and {len(checks)} exact motion-coordinate probes passed; raw display coords: "
          f"{old_oob} outside motion extent, {old_wrong_in_bounds} wrong within extent.")


if __name__ == "__main__":
    test_scaled_taa_velocity()
