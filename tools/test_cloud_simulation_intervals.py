"""Fold the real CloudIntervals with DXC. Set DXC or put dxc on PATH; no GPU required."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

MEDIUM = Path(__file__).resolve().parents[1] / 'shader/hlsl/CloudMedium.hlsli'
PARAMS = """
// As in FillSimulationConstants: a single layer, 64 units across, centred on XZ=0.
static float4 probeLayer;
static uint mode;
#define CloudSimulation float4(-32, -32, 1.0/64, mode == 3 ? 0 : (mode == 4 ? 2 : mode))
#define CloudGaussian float4(mode >= 3,0,64,1)
#define CloudQuality uint4(64, 4, 0, 1)
#define CloudLayer probeLayer
"""
PROBE = """
RWStructuredBuffer<uint4> Hits : register(u0);
uint4 measure(float3 origin, float3 ray, float limit, uint kind, float4 activeLayer)
{
    probeLayer = activeLayer;
    mode = kind;
    float2 intervals[4];
    uint count = CloudIntervals(origin, ray, limit, intervals);
    return uint4(count, asuint(intervals[0]), asuint(intervals[1].x));
}
[numthreads(1,1,1)] void main() {
"""


def cases():
    # Interval before the opaque receiver/trace limit. XZ faces are included,
    # but a horizontal ray lying on the top/bottom of the layer has zero density.
    layer = (10, 50, 1, 1)
    for sign in (-1, 1):
        for swap in (False, True):
            ray = (0, 0, sign) if swap else (sign, 0, 0)
            for start, y, offset, limit, expected in [
                (-100, 20, 0, 2000, (68, 132)), (-100, 20, 0, 90, (68, 90)),
                (-100, 20, 0, 68, None), (0, 20, 0, 20, (0, 20)),
                (0, 20, 0, 2000, (0, 32)), (32, 20, 0, 2000, None),
                (-32, 20, 0, 2000, (0, 64)), (33, 20, 0, 2000, None),
                (-100, 10, 0, 2000, None), (-100, 50, 0, 2000, None),
                (-100, 20, -32, 2000, (68, 132)), (-100, 20, 32, 2000, (68, 132)),
                (-100, 20, -32.01, 2000, None), (-100, 20, 32.01, 2000, None),
            ]:
                pos = (offset, y, sign * start) if swap else (sign * start, y, offset)
                yield pos, ray, limit, 2, layer, expected

    yield (0, 0, 0), (0, 1, 0), 100, 2, layer, (10, 50)
    yield (0, 60, 0), (0, -1, 0), 100, 2, layer, (10, 50)
    yield (-48, 0, 0), (.8, .6, 0), 100, 2, layer, (20, 50/.6)
    yield (-48, 20, 16), (.8, 0, .6), 100, 2, layer, (20, 16/.6)
    yield (-48, 20, 20), (.8, 0, .6), 100, 2, layer, None  # corner touch
    # A tiny nonzero slope can still enter the volume before the trace limit.
    yield (-32, 10 - 2**-16, 0), (1, 2**-20, 0), 100, 2, layer, (16, 64)
    yield (0, 50 + 2**-16, 32), (0, -2**-20, -1), 100, 2, layer, (16, 64)
    yield (0, 20, 0), (0, 0, 1), 0, 2, layer, None
    # Preserve the distance to the upper face before dividing by a tiny slope.
    for swap in (False, True):
        p = 32 - 15 * 2**-19
        eye = (0, 20, p) if swap else (p, 20, 0)
        ray = (1, 0, 2**-20) if swap else (2**-20, 0, 1)
        yield eye, ray, 100, 2, layer, (0, 30)
    for empty in [(10, 50, 0, 0), (10, 50, 0, 1), (10, 50, 1, 0), (20, 20, 1, 1)]:
        yield (0, 20, 0), (1, 0, 0), 100, 2, empty, None
    # Opt-in Gaussian bank is finite; an enabled simulation still takes precedence.
    yield (-100, 20, 0), (1, 0, 0), 2000, 3, layer, (68, 132)
    yield (-100, 20, 0), (1, 0, 0), 72, 3, layer, (68, 72)
    yield (-100, 20, 0), (1, 0, 0), 68, 3, layer, None
    yield (-100, 20, 33), (1, 0, 0), 2000, 3, layer, None
    yield (-100, 20, 33), (1, 0, 0), 2000, 4, layer, None
    yield (0, 0, 0), (0, 1, 0), 2000, 3, layer, (10, 50)
    for mode in (0, 1):  # procedural and tiled clouds remain unbounded horizontally
        yield (-100, 20, 200), (1, 0, 0), 2000, mode, layer, (0, 2000)
        yield (100, 0, 200), (0, 1, 0), 40, mode, layer, (10, 40)


def test_cloud_simulation_intervals():
    source = MEDIUM.read_text(encoding='utf-8')
    start = source.index('CloudLayerParameters GetCloudLayer')
    checks = list(cases())
    lines = ['#define CLOUD_MEDIUM_NO_SCENE_LIGHTS', source[:start].replace(
        "bool CloudUsesGaussian()", PARAMS + "\nbool CloudUsesGaussian()"), source[start:], PROBE]
    for i, (p, ray, limit, mode, layer, _) in enumerate(checks):
        lines.append(f'Hits[{i}] = measure(float3{p}, float3{ray}, {limit}, {mode}, float4{layer});')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018',
                        '-WX', '-O3', '-I', MEDIUM.parent, '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(index) for index, _ in stores) == list(range(len(checks)))
    failures = []
    for index, values in stores:
        count, *bits = map(int, re.findall(r'i32 (-?\d+)', values))
        actual = struct.unpack('3f', struct.pack('3i', *bits))
        _, _, limit, _, _, hit = checks[int(index)]
        expected = (*hit, limit) if hit else (limit, limit, limit)
        matches = all(math.isclose(a, b, rel_tol=1e-6) for a, b in zip(actual, expected))
        if count != int(hit is not None) or not matches:
            failures.append((checks[int(index)], count, actual))
    assert not failures, (len(failures), failures[:3])
    print(f'PASS: {len(checks)} cloud interval cases')


if __name__ == '__main__':
    test_cloud_simulation_intervals()
