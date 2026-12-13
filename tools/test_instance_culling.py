"""Run with DXC on PATH (or set DXC). No D3D device is required."""
from itertools import product
from math import cos, dist, isclose, isfinite, sin
import os
from pathlib import Path
from random import Random
import re
import struct
import subprocess
import tempfile

SHADER = Path(__file__).resolve().parents[1] / 'shader/hlsl/GpuInstanceCullLodCS.hlsl'


def cases():
    # (row-vector transform, local half-size, translation X, culled by x >= 0, orthogonal rows)
    # A 45-degree child rotated before the parent's 2:1 scale projects to x = -2.5 + 2*sqrt(2).
    c = 0.5 ** 0.5
    shear = ((2*c, c, 0), (-2*c, c, 0), (0, 0, 1))
    # Exercise the xy, xz and yz cross terms separately.
    for order in ((0, 1, 2), (0, 2, 1), (2, 0, 1)):
        yield [shear[i] for i in order], [(1, 1, .1)[i] for i in order], -2.5, False, False
    yield shear, (1, 1, .1), -4, True, False
    yield ((-2, 0, 0), (0, 1, 0), (0, 0, 0)), (1, 0, 0), -2, False, True  # touching

    rng = Random(12345)
    for orthogonal in (True, False):
        for _ in range(128):
            a, b = rng.uniform(-3.14, 3.14), rng.uniform(-3.14, 3.14)
            rotation = ((cos(a), sin(a)*cos(b), sin(a)*sin(b)),
                        (-sin(a), cos(a)*cos(b), cos(a)*sin(b)), (0, -sin(b), cos(b)))
            scale = [rng.choice((-1, 1)) * 10**rng.uniform(-4, 4) for _ in range(3)]
            # S*R has orthogonal rows; R*S generally does not.
            rows = [[v * scale[i if orthogonal else j] for j, v in enumerate(row)]
                    for i, row in enumerate(rotation)]
            yield rows, [10**rng.uniform(-2, 2) for _ in range(3)], 0, False, orthogonal


def probe(inputs, tmp):
    # Have DXC constant-fold the production culling block, including the plane comparison.
    source = SHADER.read_text(encoding='utf-8')
    start = source.index('const float3 worldCenter =')
    body = source[start:source.index('if (!culled)', start)].rsplit('}', 1)[0]
    code = source[:source.index('struct InstanceTransform')] + '''
RWByteAddressBuffer Results : register(u0);
static const float4 FrustumPlanes[6] = {
    float4(1,0,0,0), float4(-1,0,0,100), float4(0,1,0,100),
    float4(0,-1,0,100), float4(0,0,1,100), float4(0,0,-1,100)};
uint2 Test(InstanceInput instance) {
    bool culled = false;
''' + body + '''
    return uint2(asuint(worldRadius), culled ? 1u : 0u);
}
[numthreads(1,1,1)] void main() {
    InstanceInput instance = (InstanceInput)0;
'''
    probes = []
    for i, (rows, extents, x, _, _) in enumerate(inputs):
        matrix = [v for row in rows for v in (*row, 0)] + [x, 0, 0, 1]
        probes.append(f'instance.World = float4x4({", ".join(map(str, matrix))});\n'
                      f'instance.LocalExtents = float4({", ".join(map(str, extents))}, 0);\n'
                      f'Results.Store2({8*i}, Test(instance));\n')
    fixture = tmp / 'probe.hlsl'
    dxc = [os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-O3', '-WX']
    subprocess.run([*dxc, SHADER, '-Fo', tmp / 'cull.cso'], check=True)
    asm = tmp / 'probe.ll'
    stores = []
    # Compile in batches to bound DXC's cost of unrolling and folding the six plane tests.
    for base in range(0, len(probes), 32):
        fixture.write_text(code + ''.join(probes[base:base+32]) + '}\n', encoding='utf-8')
        subprocess.run([*dxc, fixture, '-Fo', tmp / 'probe.cso', '-Fc', asm], check=True)
        stores.extend(re.findall(r'@dx.op.bufferStore\.i32\(.*?i32 (\d+), i32 undef, i32 (\d+), i32 ([01]),',
                                 asm.read_text(encoding='utf-8')))
    assert len(stores) == len(inputs), f'Expected {len(inputs)} constant writes; got {len(stores)}'
    return {int(offset): (struct.unpack('<f', struct.pack('<I', int(bits)))[0], flag == '1')
            for offset, bits, flag in stores}


def test_instance_culling():
    inputs = list(cases())
    with tempfile.TemporaryDirectory() as tmp:
        results = probe(inputs, Path(tmp))
    origin = (0, 0, 0)
    for i, (rows, extents, _, expected, orthogonal) in enumerate(inputs):
        radius, culled = results[8*i]
        assert culled == expected, (i, radius, culled, expected)
        # Independent reference: transform all eight corners relative to the center.
        corners = ([sum(sign[k] * extents[k] * rows[k][j] for k in range(3)) for j in range(3)]
                   for sign in product((-1, 1), repeat=3))
        required = max(dist(origin, corner) for corner in corners)
        old = dist(origin, extents) * max(dist(origin, row) for row in rows)
        assert isfinite(radius) and radius * 1.000002 >= max(old, required), (i, radius, old, required)
        if orthogonal:
            assert isclose(radius, old, rel_tol=2e-6), (i, radius, old)
    print(f'PASS: production shader compiled; {len(inputs)} instance bounds and plane tests')


if __name__ == '__main__':
    test_instance_culling()
