"""Fold the production cloud temporal resolve over a foreground silhouette. Set DXC or put dxc on PATH."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

# The center is clear; only the right column of the 3x3 neighborhood is cloudy.
# The previous frame saw that cloud at the center, before a foreground object moved in.
INPUTS = """
struct PSInputPostProcess { float4 Position; float2 TexCoord; };
static const float4 CloudExtent = float4(6,6,3,3), CloudTrace = float4(2000,0,1,1);
static const float4x4 CloudPreviousViewProjection = float4x4(0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,1);
static float4 CloudTemporal;
static uint4 CloudQuality;
static float4 PPCameraPos;
static float2 bounds, depths;
static bool ortho;
static uint3 reads;
#define PPInvViewProjection 0
bool CameraProjectionIsOrthographic(float m) { return ortho; }
float3 CameraRayOrigin(float2 uv, float3 p, float m) { return p; }
float3 ReconstructPostProcessViewRayCommon(float2 uv) { return float3(0,1,0); }
float2 CloudHeightBounds() { return bounds; }
float2 LoadDepth(int3 p) { ++reads.y; return depths; }
float4 LoadColor(int3 p) { ++reads.x; return p.x == 2 ? float4(1,.5,.25,0) : float4(0,0,0,1); }
float4 LoadHistory(float2 uv) { ++reads.z; return float4(1,.5,.25,0); }
"""
RUN = """
RWStructuredBuffer<uint4> Results : register(u0);
[numthreads(1,1,1)] void main()
{
    PSInputPostProcess input = { float4(1.5,1.5,0,1), float2(.5,.5) };
"""

# Camera Y, active height bounds, scene distance, ortho, jitter, debug, history weight, reuse.
CASES = [
    ('foreground below cloud', 0, (100,300), 10, False, True, 0, .9, False),
    ('foreground above cloud', 500, (100,300), 199, False, True, 0, .9, False),
    ('negative altitude', -40, (-20,10), 19, False, True, 0, .9, False),
    ('near boundary', 0, (100,300), 99.999, False, True, 0, .9, False),
    ('on boundary', 0, (100,300), 100, False, True, 0, .9, True),
    ('can reach cloud', 0, (100,300), 120, False, True, 0, .9, True),
    ('inside layer', 150, (100,300), 1, False, True, 0, .9, True),
    ('other layer in reach', 0, (5,300), 10, False, True, 0, .9, True),
    ('sky hole', 0, (100,300), 2000, False, True, 0, .9, True),
    ('orthographic fixed origin', 0, (100,300), 10, True, False, 0, .9, False),
    ('orthographic moving origin', 0, (100,300), 99.999, True, True, 0, .9, True),
    ('debug display', 0, (100,300), 2000, False, False, 2, .9, False),
    ('no history', 0, (100,300), 2000, False, False, 0, 0, False),
]


def test_cloud_resolve_visibility():
    shader = (SHADERS / 'CloudResolvePS.hlsl').read_text(encoding='utf-8-sig')
    body = shader[shader.index('bool TryCloudHistoryUv('):]
    body = body.replace('CloudDepth.Load', 'LoadDepth').replace('CloudScatteringTransmittance.Load', 'LoadColor')
    body = body.replace('CloudHistory.SampleLevel(CloudClamp, previousUv, 0)', 'LoadHistory(previousUv)')
    body = body.replace('float4 main(', 'float4 Resolve(').replace(' : SV_Target0', '')
    lines = [INPUTS, body, RUN]
    for i, (_, height, span, depth, ortho, jitter, debug, blend, _) in enumerate(CASES):
        lines.extend([
            f'PPCameraPos=float4(0,{height},0,1); bounds=float2{span}; depths=float2({depth},2000);',
            f'CloudTemporal=float4(0,{blend},{int(jitter)},0); CloudQuality=uint4(64,4,{debug},1);',
            f'ortho={int(ortho)}; reads=0; Results[{i*2}]=asuint(Resolve(input));',
            f'Results[{i*2+1}]=uint4(reads,0);',
        ])
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        probe = tmp / 'probe.hlsl'
        probe.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018', '-WX', '-O3',
                        '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', probe], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    values = {int(i): [int(v) & 0xffffffff for v in re.findall(r'i32 (\S+?)(?:,|$)', raw)] for i, raw in stores}
    assert sorted(values) == list(range(2 * len(CASES)))
    errors = []
    for i, (name, _, _, _, _, _, debug, blend, reuse) in enumerate(CASES):
        actual = struct.unpack('4f', struct.pack('4I', *values[2*i]))
        # 3 of 9 covered, clipped to mean + 1.25 sigma, before temporal blending.
        coverage = blend * (1 + 1.25 * math.sqrt(2)) / 3 if reuse else 0
        reference = coverage, coverage / 2, coverage / 4, 1 - coverage
        reads = [9 if reuse else 1, int(not debug and blend > 0), int(reuse), 0]
        if values[2*i+1] != reads or not all(math.isclose(a, b, abs_tol=1e-6) for a, b in zip(actual, reference)):
            errors.append(f'{name}: {actual} reads {values[2*i+1]} != {reference} reads {reads}')
    assert not errors, '\n'.join(errors)
    print(f'PASS: {len(CASES)} cloud temporal silhouette and texture-read cases')


if __name__ == '__main__':
    test_cloud_resolve_visibility()
