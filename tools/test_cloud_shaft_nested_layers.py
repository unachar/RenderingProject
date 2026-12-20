"""Compare production direct cloud-shadow quadrature with exact additive slabs (DXC; no GPU)."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / "shader/hlsl"
DXC = os.environ.get("DXC", "dxc")


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index("\n}", start) + 2]


PROBE = """
struct CloudLayerParameters { float4 Layer; };
static uint4 CloudQuality;
static float4 layers[4], CloudSimulation;
#define CloudLayer layers[0]
#define CloudShape float4(0,0,0,1)
static float4 CloudTrace;
static float CloudSampleFootprint;
static uint samples;
bool CloudUsesGaussian() { return false; }
bool CloudUsesSimulation() { return false; }
float2 CloudGaussianSpan(float3 p,float3 d,float limit) { return 0; }
float2 CloudGaussianPath(float3 p,float3 d,float2 span) { return 0; }
CloudLayerParameters GetCloudLayer(uint i) { CloudLayerParameters p; p.Layer=layers[i]; return p; }
float CloudRaymarchLayerDensity(float3 p,CloudLayerParameters l,uint index) {
    if(l.Layer.z>0 && l.Layer.w>0 && p.y>l.Layer.x && p.y<l.Layer.y) {
        ++samples;
        return l.Layer.w;
    }
    return 0;
}
float CloudDensity(float3 p) {
    float d=0;
    [unroll] for(uint i=0;i<4;++i)
        if(i<CloudQuality.w) d+=CloudRaymarchLayerDensity(p,GetCloudLayer(i),i);
    return d;
}
"""


def cases():
    # 5 m of dense cloud embedded in a much thicker haze layer. A moving light can
    # move the old bin midpoint from one side to the other without moving the cloud.
    nest = [(0, 900, .000503), (350, 355, .010)]
    for deg in (22.60, 22.65):
        yield nest, 0, math.sin(math.radians(deg)), 1000, 200, 8
    for deg in [27.30, 27.35, 15, 5.5, 1.25, 90, -29]:
        dy = math.sin(math.radians(deg))
        yield nest, (-10 if dy > 0 else 950), dy, 2000, 200, 8
    for shape in [nest, list(reversed(nest)), [(0, 900, .000503)],
                  [(0, 700, .0005), (350, 355, .010), (360, 390, .002), (865, 900, .0003)],
                  [(0, 700, .0005), (350, 355, 0), (350, 355, .013), (350, 355, .005)],
                  [(350, 355, .010), (100, 105, .020)], []]:
        for y, dy, limit in [(-1, 1, 352), (353, -1, 1000), (352, 0, 800)]:
            yield shape, y, dy, limit, 220, 8
    yield [(0, 900, 1), (10, 11, 1)], -10, 1, 2000, 200, 8


def expected(layers, y, dy, limit):
    mass = 0.0
    for lo, hi, density in layers:
        if not dy:
            mass += limit * density if lo < y < hi else 0.0
        else:
            a, b = sorted(((lo-y)/dy, (hi-y)/dy))
            mass += max(0, min(limit, b) - max(0, a)) * density
    return min(256, mass)


def test_cloud_shaft_nested_layers():
    source = (SHADERS / "CloudMedium.hlsli").read_text(encoding="utf-8-sig")
    pieces = [PROBE]
    for signature in ["void SortCloudIntervalPair(", "float2 ClipCloudSimulationAxis(", "uint CloudIntervals(",
                      "float CloudMarchOpticalDepth("]:
        code = function(source, signature)
        code = code.replace("[loop] for (uint i = 0; i < effectiveSteps", "[unroll(32)] for (uint i = 0; i < effectiveSteps")
        pieces.append(code.replace("[loop]", "[unroll(4)]"))
    preamble = "\n".join(pieces) + """
RWStructuredBuffer<uint4> Results : register(u0);
[numthreads(1,1,1)] void main() {
"""
    checks = list(cases())
    results = []
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        for start in range(0, len(checks), 4):
            lines = [preamble]
            for i, (stack, y, dy, limit, near, steps) in enumerate(checks[start:start+4], start):
                lines.append("{")
                for k in range(4):
                    lo, hi, density = stack[k] if k < len(stack) else (0,0,0)
                    lines.append(f"layers[{k}]=float4({lo},{hi},1,{density:.12g});")
                lines.append(f"CloudQuality=uint4(64,{steps},0,{len(stack)}); CloudTrace={limit}; samples=0;"
                             f"CloudSampleFootprint=0.3; float mass=CloudMarchOpticalDepth(float3(0,{y},0),"
                             f"float3({math.sqrt(max(0,1-dy*dy)):.12g},{dy:.12g},0),{near},.0093);"
                             f"Results[{i}]=uint4(asuint(mass),samples,asuint(CloudSampleFootprint),0); }}")
            (tmp / "probe.hlsl").write_text("\n".join(lines + ["}"]), encoding="utf-8")
            subprocess.run([DXC, "-T", "cs_6_0", "-E", "main", "-HV", "2018", "-WX", "-O3", "-Fc",
                            tmp / "folded.ll", "-Fo", tmp / "probe.dxil", tmp / "probe.hlsl"], check=True)
            asm = (tmp / "folded.ll").read_text(encoding="utf-8")
            stores = re.findall(r"@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, i32 (\d+), i32 (\d+), i32 (\d+), i32 0, i8 15\)", asm)
            assert len(stores) == min(4, len(checks)-start), (start, stores)
            for idx, bits, taps, footprint in sorted(stores, key=lambda s:int(s[0])):
                packed = struct.pack("II", int(bits), int(footprint))
                mass, restored = struct.unpack("ff", packed)
                stack, y, dy, limit, near, steps = checks[int(idx)]
                ref = expected(stack, y, dy, limit)
                assert math.isclose(restored, .3, abs_tol=1e-6)
                # Each layer is in at most one merged span. No more than one
                # sample of it per original bin. Grazing caps at max(steps,24).
                assert int(taps) <= max(steps, 24) * len(stack)
                results.append((int(idx), mass, ref, int(taps)))
    worst = max(results, key=lambda r:abs(r[1]-r[2]))
    print("direct shadows: first two adjacent elevations", [(math.exp(-m), math.exp(-r), n) for _,m,r,n in results[:2]])
    failures = [x for x in results if not math.isclose(x[1], x[2], abs_tol=2e-5, rel_tol=2e-5)]
    assert not failures, (len(failures), "worst", worst)
    print(f"PASS: {len(results)} nested, partial, reordered, coincident and grazing slab rays; "
          f"max absolute mass error {abs(worst[1]-worst[2]):.3g}")


if __name__ == "__main__":
    test_cloud_shaft_nested_layers()
