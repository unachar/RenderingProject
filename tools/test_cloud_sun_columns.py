"""Fold CloudSunVolumeCS for a uniform field; check every stored boundary against ray/box overlap."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile


SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

# One column, centred at the requested base. Only the inputs and texture-backed density are replaced.
PROBE = """
#define main writeColumn
#define RowStride 1
#define RowPhase 0
static float2 baseAtBottom, slope;
static float radius, sigma;
static uint mode;
#define CloudSunGrid float4(baseAtBottom,10,50)
#define CloudSunLight float4(slope,128,1)
#define CloudSunSampling float4(1,8,64,.4)
#define CloudQuality uint4(64,8,0,1)
#define CloudSimulation float4(-radius,-radius,.5/radius,mode)
#define CloudShape float4(0,0,0,1)
#define CloudLayer float4(10,50,1,1)
CloudLayerParameters layer0(uint slot)
{
    CloudLayerParameters layer = (CloudLayerParameters)0;
    layer.Layer = CloudLayer;
    return layer;
}
float extinction(float3 p, CloudLayerParameters layer, uint index)
{
    return mode != 2 || all(abs(p.xz) <= radius) ? sigma : 0;
}
#define GetCloudLayer layer0
#define CloudRaymarchLayerDensity extinction
"""


def cases():
    for sign in [-1, 1]:
        for swap in [False, True]:
            for start, step, cross, width in [
                (-100, 10, 0, 1),       # slips between sample midpoints
                (-125, 10, 0, 1),       # midpoint inside, but only a narrow chord
                (-18, 1, 0, 13),        # partial last slice
                (-24, 1, 0, 24),        # parallel to a face
                (-23, 1, 16, 16),       # exactly on the other face
                (-23, 1, 16.01, 16),    # just outside
                (2, 0, 0, 1), (0, 0, 0, 1),
                (16 - 15 * 2**-19, 2**-19, 0, 16),
            ]:
                pos = (sign * start, cross)
                ray = (sign * step, 0)
                yield (pos[::-1], ray[::-1], width, 2, .125) if swap else (pos, ray, width, 2, .125)
    yield (-36, 1), (3, 1), 12, 2, .125
    yield (-36, 4), (3, 1), 12, 2, .125  # corner touch
    for mode in [0, 1]:
        yield (400, 0), (10, 0), 1, mode, .125  # unbounded horizontally
        yield (400, 0), (10, 0), 1, mode, 2     # saturated column


def expected(pos, ray, radius, mode, sigma, boundary):
    lo, hi = 40 - boundary * 5, 40
    if mode == 2:
        for x, step in zip(pos, ray):
            if step:
                a, b = (-radius - x) / step, (radius - x) / step
                lo, hi = max(lo, min(a, b)), min(hi, max(a, b))
            elif abs(x) > radius:
                return 0
    return min(256, max(0, hi - lo) * math.hypot(*ray, 1) * sigma)


def test_cloud_sun_columns():
    source = (SHADERS / 'CloudSunVolumeCS.hlsl').read_text(encoding='utf-8-sig')
    offset = source.index('[numthreads')
    checks = list(cases())
    # The nested integration bound depends on the staged ray direction. Give
    # DXC the production cap instead of requiring it to infer it while unrolling
    # the fixture's many inlined calls.
    entry = (source[offset:]
             .replace('[loop] for (uint index', '[unroll(1)] for (uint index')
             .replace('[loop] for (uint j', '[unroll(6)] for (uint j'))
    parts = [source[:offset], PROBE, entry.replace('[loop]', '[unroll]'),
             '#undef main\n[numthreads(1,1,1)] void main() {']
    for pos, ray, radius, mode, sigma in checks:
        parts.append(f'baseAtBottom=float2{pos}; slope=float2{ray}; radius={radius}; '
                     f'mode={mode}; sigma={sigma}; writeColumn(0,0);')
    with tempfile.TemporaryDirectory() as temp:
        path = Path(temp)
        (path / 'probe.hlsl').write_text('\n'.join(parts + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_0', '-E', 'main', '-HV', '2018',
                        '-I', SHADERS, '-WX', '-O3', '-Fo', path / 'probe.dxil', '-Fc', path / 'probe.ll',
                        path / 'probe.hlsl'], check=True)
        asm = (path / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.textureStore.f32\(.*?i32 0, i32 0, i32 (\d+), float ([^,]+),', asm)
    assert len(stores) == len(checks) * 9
    errors = []
    for i, (z, value) in enumerate(stores):
        assert int(z) == i % 9
        actual = struct.unpack('>d', bytes.fromhex(value[2:]))[0] if value.startswith('0x') else float(value)
        target = expected(*checks[i // 9], int(z))
        if not math.isclose(actual, target, abs_tol=2e-6, rel_tol=2e-6):
            errors.append((checks[i // 9], z, target, actual))
    assert not errors, (len(errors), errors[:3])
    print(f'PASS: {len(stores)} sun optical depth boundaries')


if __name__ == '__main__':
    test_cloud_sun_columns()
