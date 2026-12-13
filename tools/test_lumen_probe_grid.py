"""DXC-fold the production Lumen probe grid and bilateral gather on a synthetic plane."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = os.environ.get('DXC') or ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def fixture():
    shader = (ROOT / 'shader/hlsl/LumenPasses.hlsli').read_text(encoding='utf-8')
    trace = shader[shader.index('void LumenTraceProbes('):]
    center = re.search(r'uint2 pixel = (.+);', trace)[1]
    start = shader.index('float2 LumenProbeGridPosition(')
    gather = shader.index('bool LumenGatherIrradiance(')
    body = shader[gather:]

    def section(begin, end):
        return body[body.index(begin):body.index(end)]

    grid = section('    int2 base;', '    uint probeBase =')
    taps = section('    float totalWeight', '        uint index = probeBase')
    reject = section('        float normalAgreement =', '        if (!LumenProbeVisible')
    normalize = section('        totalWeight += weight;', '    return all(isfinite(irradiance))')
    # Stub buffers and visibility with a flat plane, small opposite RGB slopes,
    # a constant channel and affine hit distance. Check finiteness in Python
    # because DXC leaves isfinite unfolded.
    return shader[start:gather] + '''
struct LumenProbe { float4 Position; float4 Normal; };
static const float4 LumenSettings = 0;
bool Gather(uint2 pixel, uint2 ReflectionExtent, uint spacing, float cosine, float depth, float signZ,
            out float3 irradiance, out float distance)
{
    uint4 LumenGrid = uint4((ReflectionExtent + spacing - 1) / spacing, spacing, 0);
    float3 position = float3(pixel, 0);
    float3 normal = float3(0, 0, signZ);
    irradiance = 0;
    distance = 0;
''' + grid + taps.replace('for (uint i', '[unroll] for (uint i') + '''
        uint2 traced = ''' + center + ''';
        bool first = all(probe == 0);
        LumenProbe guide;
        guide.Position = float4(traced, first ? depth : 0, 1);
        float nz = first ? cosine : 1;
        guide.Normal = float4(sqrt(1 - nz * nz), 0, signZ * nz, 0);
''' + reject + '''
        float2 uv = float2(traced) / ReflectionExtent;
        irradiance += float3(0.5f + 0.05f * uv.x, 0.5f - 0.05f * uv.y, 0.5f) * weight;
        distance += (1 + uv.x + uv.y) * weight;
''' + normalize + '''    return true;
}
float4 Probe(uint2 pixel, uint2 extent, uint spacing, float cosine, float depth, float signZ)
{
    float3 light;
    float hit;
    bool valid = Gather(pixel, extent, spacing, cosine, depth, signZ, light, hit);
    return valid ? float4(light, hit) : -1;
}
RWTexture2D<float4> Output;
[numthreads(1, 1, 1)] void main() {
'''


def axis(p, extent, spacing):
    centers = [min(i + spacing // 2, extent - 1) for i in range(0, extent, spacing)]
    if spacing >= 12:  # Nearest, breaking ties toward the higher index.
        return min(centers, key=lambda x: (abs(p - x), -x))
    return min(max(p, centers[0]), centers[-1])


def cases():
    for s in range(4, 17):
        m = s // 2
        midpoint = (3 * s + m) // 2
        samples = [(1, 1, 0, 0), (m, s - 1, m - 1, 0), (s, 3 * s, 0, 3 * s - 1),
                   (3 * s, 3 * s, m, m), (3 * s + 1, 2 * s + 2, 3 * s, 2 * s + 1),
                   (3 * s + 1, 2 * s + 2, 3 * s - 1, 2 * s - 1), (16384, 8191, 800 * s + m, 1023)]
        # Cross both a regular center and the midpoint of a shortened last interval.
        for i in (-1, 0, 1):
            samples.append((4 * s, 2 * s, s + m + i, s + m - i))
            samples.append((2 * s + 1, 2 * s + 1, midpoint + i, 2 * s))
        for w, h, x, y in samples:
            yield (w, h, x, y, s, 1, 0, 1), (axis(x, w, s), axis(y, h, s))
    for sign in (-1, 1):
        for cosine, depth in [(-1, 0), (1, -.1), (1, .1)]:
            # No neighbor may fill in a discarded exact center. At the
            # midpoint, keep the remaining guide and normalize its weight.
            yield (16, 16, 4, 4, 8, cosine, depth, sign), None
            yield (16, 16, 8, 4, 8, cosine, depth, sign), (12, 4)
        yield (16, 16, 8, 4, 8, .95, 0, sign), (28 / 3, 4)
        for depth in (-.01, .01):
            yield (16, 16, 8, 4, 8, 1, depth, sign), (8, 4)


def test_probe_grid():
    code = fixture()
    inputs = list(cases())
    with tempfile.TemporaryDirectory(prefix='lumen_grid_') as tmp:
        src, asm = Path(tmp) / 'grid.hlsl', Path(tmp) / 'grid.ll'
        for start in range(0, len(inputs), 16):
            batch = inputs[start:start + 16]
            stores = ''.join(f'Output[uint2({i},0)] = Probe(uint2({x},{y}), uint2({w},{h}), {s}, {c}, {d}, {n});\n'
                             for i, ((w, h, x, y, s, c, d, n), _) in enumerate(batch))
            src.write_text(code + stores + '}\n', encoding='utf-8')
            subprocess.run([DXC, '-T', 'cs_6_5', '-E', 'main', '-HV', '2021', '-O3', '-Fo', Path(tmp) / 'grid.cso',
                            '-Fc', asm, src], check=True)
            lines = [line for line in asm.read_text().splitlines() if 'call void @dx.op.textureStore' in line]
            assert len(lines) == len(batch)
            for (test, point), line in zip(batch, lines):
                values = re.findall(r', float ([^,]+)', line)
                result = [struct.unpack('>d', bytes.fromhex(v[2:]))[0] if v.startswith('0x') else float(v)
                          for v in values]
                expected = [-1] * 4
                if point is not None:
                    x, y = point[0] / test[0], point[1] / test[1]
                    expected = [.5 + .05 * x, .5 - .05 * y, .5, 1 + x + y]
                assert len(result) == 4 and all(map(math.isfinite, result)), (test, result)
                assert all(math.isclose(a, b, abs_tol=1e-6) for a, b in zip(result, expected)), (
                    test, result, expected)
    print(f'{len(inputs)} Lumen probe grid and bilateral cases passed')


if __name__ == '__main__':
    test_probe_grid()
