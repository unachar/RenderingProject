"""DXC regression: distinguish rejected specular directions from traced sky misses."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
VERSION = ET.parse(ROOT / 'config/msbuild/Directory.Build.props').findtext('.//{*}DirectXShaderCompilerPackageVersion')
DXC = os.environ.get('DXC') or ROOT / f'packages/Microsoft.Direct3D.DXC.{VERSION}/build/native/bin/x64/dxc.exe'


def distance_probe():
    shader = (ROOT / 'shader/hlsl/RayReflectionsCS.hlsl').read_text(encoding='utf-8')
    start = shader.index('void TraceReflectionPixel(')
    trace = shader[start:shader.index('\n}', start)]
    # Exercise the production reject, nearest-hit and packing logic. Substitute
    # deterministic directions and query results instead of requiring DXR.
    setup = trace[trace.index('\n', trace.index('ray.TMax =')):trace.index('    float3 radiance = 0;')]
    reject = trace[trace.index('        float nDotL ='):trace.index('        CountTelemetryRay(')]
    reject = re.sub(r'^ *RayQuery<.*$', '', reject, flags=re.MULTILINE)
    closest = trace[trace.index('        if (sampleHit &&'):trace.index('        float masking =')]
    pack = trace[trace.index('    float4 hitClip ='):]
    # DXC does not fold the SDK's isnan/isinf checks. All fixture inputs
    # are finite and in range; exercise normalization and packing without sanitization.
    pack = pack.replace('normalizedDistance, true);', 'normalizedDistance, false);')
    return '''
#if USE_NRD
#include "NRD.hlsli"
#endif
uint Check(uint modes, uint count, bool directNrd, float expected, float signedHit) {
    float4 ReflectionStability = float4(1, .25, 0, directNrd);
    float4x4 ReflectionView = float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    float4x4 ReflectionViewProjection = ReflectionView;
    ReflectionViewProjection[3][3] = 15;
    float3 position = float3(0, 0, 10), normal = float3(0, 0, 1);
    float roughness = count == 4 ? .2f : .35f;
    float3 radiance = 0, nearestHitPosition = position;
    RayDesc ray;
    ray.Origin = position;
''' + setup + '''
    [unroll] for (uint i = 0; i < count; ++i) {
        // 0: inward, 1: black sky, 2: on-screen, 3: off-screen.
        uint mode = (modes >> (2*i)) & 3;
        float3 direction = float3(0, 0, mode == 0 ? -1 : 1);
''' + reject + '''
        bool sampleHit = mode >= 2;
        float sampleDistance = sampleHit ? (mode == 2 ? 2 : 8) : 65504;
''' + closest + '''
    }
    float4 ReflectionRadiance[1], NoisyRadiance[1];
    uint pixel = 0, storage = 0;
''' + pack + '''
#if USE_NRD
    expected = REBLUR_FrontEnd_GetNormHitDist(expected, 10, float3(3, .1, 20), roughness);
#endif
    return uint(any(ReflectionRadiance[0] != float4(0,0,0,signedHit))) +
           uint(any(NoisyRadiance[0] != float4(0,0,0,expected)));
}
RWTexture2D<uint> Errors;
[numthreads(1, 1, 1)] void main() {
    uint errors = 0;
'''


def test_distance():
    # The raw miss sentinel stays zero even for a real black sky. Adaptive
    # replay only stores raw RGBA and cannot distinguish the two zero cases.
    cases = ('0', '1', '2', '3', '0000', '1111', '0010', '1000', '2030', '3100', '2013', '3210')
    with tempfile.TemporaryDirectory() as directory:
        src, asm = Path(directory) / 'probe.hlsl', Path(directory) / 'probe.ll'
        for nrd in (0, 1):
            code = distance_probe()
            for direct in (0, 1):
                for path in cases:
                    packed = sum(int(mode) << (2 * i) for i, mode in enumerate(path))
                    signed = 2 if '2' in path else -8 if '3' in path else 0
                    expected = abs(signed) or (0 if nrd and direct and not packed else 65504)
                    code += f'    errors += Check({packed}, {len(path)}, {direct}, {expected}, {signed});\n'
            src.write_text(code + '    Errors[uint2(0, 0)] = errors;\n}\n', encoding='utf-8')
            subprocess.run([DXC, src, '-E', 'main', '-T', 'cs_6_5', '-HV', '2021', '-O3',
                            '-I', ROOT / 'External/NRD/sdk/Shaders', '-D', f'USE_NRD={nrd}',
                            '-Fo', src.with_suffix('.dxil'), '-Fc', asm], check=True)
            store, = [s for s in asm.read_text().splitlines() if 'call void @dx.op.textureStore' in s]
            assert 'i32 undef, i32 0,' in store, store
            print(f'USE_NRD={nrd}: {2 * len(cases)} specular hit-distance cases passed')


if __name__ == '__main__':
    test_distance()
