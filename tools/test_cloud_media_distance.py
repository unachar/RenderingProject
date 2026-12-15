"""DXC-folded cloud composite: empty taps carry no fog distance, even with history.

Use DXC or put dxc on PATH. Test the production upsampler and media blend with
constant texture taps and an analytic homogeneous medium. No GPU required.
"""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

INPUTS = """
struct PSInputPostProcess { float4 Position; float2 TexCoord; };
struct CloudOutput { float4 Color; float2 Depth; };
static const float4 CloudExtent = float4(4,4,2,2), CloudTrace = float4(2000,0,1,1);
static const float4 CloudQuality = 0, HeightFogParams4 = 0, HeightFogParams2 = float4(0,2000,0,0);
static float4 depths, transmittance, geometry;
static bool fog;
static const float3 color = float3(4, 0.5, 0.125);
float SceneRayDistance(float2 uv, out bool background) { background = true; return CloudTrace.x; }
float2 LoadDepth(int3 p) { int i = p.x+2*p.y; return float2(geometry[i],depths[i]); }
float4 LoadCloud(int3 p) { float t = transmittance[p.x+2*p.y]; return float4(color*(1-t),t); }
CloudOutput MarchCloud(float2 uv, float2 pixel, bool jitter)
{
    CloudOutput result = {float4(color*0.25,0.75),float2(2000,60)};
    return result;
}
bool HeightFogEnabled() { return fog; }
struct HeightFogRayLighting { float dummy; };
HeightFogRayLighting HeightFogPrepareRayLighting(float3 o, float3 v) { return (HeightFogRayLighting)0; }
void HeightFogIntegrateAnalytic(HeightFogRayLighting light, float3 start, float3 ray, float d,
                                out float3 scattering, out float transmission)
{
    transmission = exp2(-d / 200.0);
    scattering = float3(0.125,0.25,0.5)*(1-transmission);
}
float4 SampleAerialPerspective(float3 ray, float d) { return float4(0,0,0,1); }
float4 CombineHeightFogAndAerial(float3 c, float t, float4 sky) { return float4(c,t); }
"""

PROBE = """
float4 ApplyMediaInFrontOfCloud(float4 cloud, float2 uv, float d, bool background)
{
    return ApplyMediaInFrontOfCloudRay(cloud, 0, float3(1,0,0), d, background);
}
"""

RUN = """
RWStructuredBuffer<uint4> Results : register(u0);
[numthreads(1,1,1)] void main()
{
    PSInputPostProcess input = (PSInputPostProcess)0;
"""

# Name, tap distances, transmittances, effective cloud distance, opacity, UV, scene depths, fog.
SKY = (2000,)*4
EDGE = (40, 2000, 40, 2000)
MIX = (0, 1, 0, 1)
CENTER = (.5, .5)
CASES = [
    ('empty', SKY, (1,)*4, 2000, 0, CENTER, SKY, True),
    ('history only', SKY, (.75,)*4, 2000, .25, CENTER, SKY, True),
    ('solid', (40,)*4, (0,)*4, 40, 1, CENTER, SKY, True),
    ('sky edge', EDGE, MIX, 40, .5, CENTER, SKY, True),
    ('off center', EDGE, MIX, 40, .25, (.625,.5), SKY, True),
    ('residual history on empty ray', EDGE, (0,.75,0,.75), 40, .625, CENTER, SKY, True),
    ('different opacity', (40,240,40,240), (0,.75,0,.75), 80, .625, CENTER, SKY, True),
    ('thin', EDGE, (.99609375,1,.99609375,1), 40, .001953125, CENTER, SKY, True),
    ('nearly transparent', EDGE, (.99951171875,1,.99951171875,1), 40, .000244140625, CENTER, SKY, True),
    ('geometry rejection', (40,240,40,240), (0,)*4, 40, 1, CENTER, (2000,10,2000,10), True),
    ('no compatible geometry', EDGE, MIX, 60, .25, CENTER, (10,)*4, True),
    ('fog off', EDGE, MIX, 40, .5, CENTER, SKY, False),
]


def test_cloud_media_distance():
    media = (SHADERS / 'CloudMediaInFront.hlsli').read_text(encoding='utf-8-sig')
    composite = (SHADERS / 'CloudCompositePS.hlsl').read_text(encoding='utf-8-sig')
    body = composite[composite.index('float4 main('):].replace('float4 main(', 'float4 Composite(')
    body = body.replace(' : SV_Target0', '').replace('CloudDepth.Load', 'LoadDepth')
    body = body.replace('CloudScatteringTransmittance.Load', 'LoadCloud')
    lines = [INPUTS, media[media.index('float4 ApplyMediaInFrontOfCloudRay('):media.rindex('#endif')],
             PROBE, body, RUN]
    for i, (_, d, t, _, _, uv, g, fog) in enumerate(CASES):
        lines.append(f'depths=float4{d}; transmittance=float4{t}; geometry=float4{g}; fog={int(fog)};')
        lines.append(f'input.TexCoord=float2{uv}; Results[{i}]=asuint(Composite(input));')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018', '-WX', '-O3',
                        '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(i) for i, _ in stores) == list(range(len(CASES)))
    errors = []
    for index, values in stores:
        name, _, _, distance, opacity, _, _, fog = CASES[int(index)]
        bits = [int(v) & 0xffffffff for v in re.findall(r'i32 (\S+?)(?:,|$)', values)]
        actual = struct.unpack('4f', struct.pack('4I', *bits))
        t = 2 ** (-distance / 200) if fog and opacity > .001 else 1
        expected = tuple(opacity * (t*c + (1-t)*s) for c, s in zip((4,.5,.125),(.125,.25,.5))) + (1-opacity,)
        if not all(math.isclose(a, b, rel_tol=2e-5, abs_tol=1e-7) for a, b in zip(actual, expected)):
            errors.append(f'{name}: {actual} != {expected}')
    assert not errors, '\n'.join(errors)
    print(f'PASS: {len(CASES)} cloud distance and HDR composite cases')


if __name__ == '__main__':
    test_cloud_media_distance()
