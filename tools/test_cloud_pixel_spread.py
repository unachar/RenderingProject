"""DXC-folded cloud camera regression; set DXC or add dxc to PATH. No GPU required."""
import math
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'
PROBE = """
#include "CloudCommon.hlsli"
RWStructuredBuffer<uint4> Results : register(u0);
uint4 measure(float2 uv, float width, float4x4 inv)
{
    float3 ray = CameraRayDirection(uv, inv);
    float2 spread = CloudPixelSpread(uv, ray, width, inv);
    float legacy = 0;
    if (!CameraProjectionIsOrthographic(inv))
        legacy = length(CameraRayDirection(uv + float2(1.0 / width, 0), inv) - ray);
    return asuint(float4(CloudFootprintAtDistance(spread, 0), CloudFootprintAtDistance(spread, 2000),
                         legacy * 2000, spread.x));
}
[numthreads(1,1,1)] void main() {
"""


def cases():
    # Reverse-Z inverse view projections, row vectors. Tilt the camera, flip Y and
    # vary subpixel jitter/translation independently from the projected view width.
    for seed, x, y, h in [(7, 1920, 1080, 1080), (19, 837, 1421, 512), (83, 1279, 719, 3840)]:
        rng = random.Random(seed)
        for scale in [1, .5, .25]:
            for sign in [-1, 1]:
                u, v = rng.random(), rng.random()
                c, s = math.cos(u), math.sin(u)
                width = math.ceil(x * scale)
                half = h * x / y / 2
                matrix = [.8*c*half, .6*half, -.8*s*half, 0, -.3*c*sign*h, .4*sign*h, .3*s*sign*h, 0,
                          -999*s, 0, -999*c, 0, 12345 + v, -25123 + u, 9000 + v, 1]
                yield u, v, width, matrix, 2 * half / width
                yield u, v, width, [-2 * z for z in matrix], 2 * half / width
                # Perspective: match the original direction differential bit for bit.
                yield u, v, width, [x/y, 0, 0, 0, 0, sign, 0, 0, 0, 0, 0, 10, u/x, v/y, 1, 0], None

    # Inspector zoom limits, including a one-pixel axis at quarter resolution.
    for x, y in [(1, 16384), (16384, 1), (1, 1), (16384, 16384)]:
        for h in [.001, 100000]:
            width = math.ceil(x / 4)
            half = h * x / y / 2
            yield .5, .5, width, [half, 0, 0, 0, 0, h/2, 0, 0, 0, 0, -999, 0, 0, 0, 1000, 1], 2 * half / width

    # Invalid orthographic inputs must not produce an infinite filter width.
    for width, w in [(960, 0), (960, 1e-8), (0, 1)]:
        yield .5, .5, width, [960, 0, 0, 0, 0, 540, 0, 0, 0, 0, -999, 0, 0, 0, 1000, w], 0


def dxil_float(value):
    return struct.unpack('>d', bytes.fromhex(value[2:]))[0] if value.startswith('0x') else float(value)


def test_cloud_pixel_spread():
    checks = list(cases())
    lines = [PROBE]
    for i, (u, v, width, matrix, _) in enumerate(checks):
        values = ','.join(str(n) for n in matrix)
        lines.append(f'Results[{i}] = measure(float2({u},{v}), {width}, float4x4({values}));')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018', '-WX', '-O3',
                        '-I', SHADERS, '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    # Some DXC builds leave isfinite(constant) as a select between the width and zero.
    finite = re.findall(r'(%\d+) = call i1 @dx.op.isSpecialFloat.f32\(i32 10, float (\S+)\)', asm)
    valid = {reg for reg, value in finite if math.isfinite(dxil_float(value))}
    selected = {reg: bits for reg, cond, bits in re.findall(r'(%\d+) = select i1 (%\d+), i32 (\d+), i32 0', asm)
                if cond in valid}
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(index) for index, _ in stores) == list(range(len(checks)))
    for index, values in stores:
        bits = [int(selected.get(v, v)) for v in re.findall(r'i32 (%?\d+)', values)]
        origin, far, legacy, slope = struct.unpack('4f', struct.pack('4I', *bits))
        expected = checks[int(index)][-1]
        if expected is None:
            assert origin == 0 and far == legacy > 0, (index, origin, far, legacy)
        else:
            assert slope == 0 and origin == far and math.isclose(far, expected, rel_tol=1e-6), (index, far, expected)
    print(f'PASS: {len(checks)} cloud camera footprint cases')


if __name__ == '__main__':
    test_cloud_pixel_spread()
