"""DXC-fold the real aerial-perspective lookup against an independent Beer-Lambert reference.
Only replace the LUT sampler with its stored first texel (S, 1-T); the production
distance mapping, partial interval and cloud/geometry shared sampling execute unchanged.
"""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def test_cloud_aerial_first_slice():
    src = (SHADERS / 'HeightFogSky.hlsli').read_text(encoding='utf-8-sig')
    start = src.index('float4 SampleAerialPerspective(')
    end = src.index('\n}', start) + 2
    # Use the real first slice distance as written by AtmosphereLutCS.
    probe = r"""
#include "AtmosphereLutCommon.hlsli"
static const float4 SkyParameters = float4(1,1,2,1), SkySunDirection = float4(1,0,0,0);
static float4 HeightFogParams2 = float4(0,0,1,0);
static float4 first;
float3 SafeNormalizeCommon(float3 v, float3 fallback) { return normalize(v); }
struct Lut {
    float4 SampleLevel(uint s, float3 uv, float lod) {
        // Unexpected access outside the first slice is a failure, not a clamp.
        return abs(uv.z * kAerialLutSize.z - .5f) < 1e-5f ? first : float4(-100,-100,-100,0);
    }
};
static Lut AerialPerspectiveLut;
static const uint SkyLutSampler = 0;
""" + src[start:end] + r"""
RWStructuredBuffer<uint4> Results;
uint4 sample(float4 firstTexel, float d, float scale) {
    first = firstTexel;
    HeightFogParams2.z = scale;
    return asuint(SampleAerialPerspective(float3(1,0,0), d*AerialLutSliceDistance(0)));
}
[numthreads(1,1,1)] void main() {
"""
    refs = []
    for opacity in (0., 1e-7, .0002, .009, .0101, .1, .5, .98, 1.):
        # Arbitrary RGB media source; two colored fixtures mimic noon/twilight.
        for sun in ((.15, .32, .81), (.95, .28, .035)):
            for distance, scale in ((0, 1), (.02, 0), (.001, 1), (.0625, 1), (.25, 1),
                                    (.5, 1), (.9999, 1), (1, 1), (2, .25)):
                f = distance * scale
                # Fully opaque half-float: only a lower bound on optical depth
                # is known; use a finite representative and preserve the endpoint.
                effective = min(opacity, 1. - 1./8192.)
                alpha = (opacity * -math.expm1(f * math.log1p(-effective)) / effective
                         if effective else 0.)
                texel = ','.join(format(c*opacity, '.10g') for c in sun) + ',' + str(opacity)
                probe += f'    Results[{len(refs)}] = sample(float4({texel}), {distance}, {scale});\n'
                refs.append((opacity, f, tuple(2*x*alpha for x in sun) + (1-alpha,)))
    probe += '}\n'
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        p, asm = folder/'probe.hlsl', folder/'probe.ll'
        p.write_text(probe, encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2021',
                        '-WX', '-O3', '-I', SHADERS, '-Fo', folder/'probe.dxil', '-Fc', asm, p], check=True)
        stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)',
                            asm.read_text(encoding='utf-8'))
    assert sorted(int(i) for i, _ in stores) == list(range(len(refs))), 'Incomplete constant folding'
    failures = []
    for idx, values in stores:
        ints = [int(v) & 0xffffffff for v in re.findall(r'i32 (\S+?)(?:,|$)', values)]
        actual = struct.unpack('4f', struct.pack('4I', *ints))
        opacity, f, reference = refs[int(idx)]
        if not all(math.isclose(a,b,rel_tol=1e-5,abs_tol=1.5e-6) for a,b in zip(actual,reference)):
            failures.append((opacity, f, actual, reference))
    assert not failures, f'{len(failures)} failures, first: {failures[:2]}'
    print(f'PASS: {len(refs)} noon/twilight aerial first-slice and vacuum checks')


if __name__ == '__main__':
    test_cloud_aerial_first_slice()
