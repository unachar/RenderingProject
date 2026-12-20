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
static float4 CloudExtent;
static uint4 reads;
static const float4 CloudTrace = float4(2000,0,1,1);
static const float4 HeightFogParams4 = 0, HeightFogParams2 = float4(0,2000,0,0);
static float4 PPCameraPos;
static uint4 CloudQuality;
static bool ortho, gaussian;
bool CloudUsesGaussian() { return gaussian; }
static float scene;
#define PPInvViewProjection 0
bool CameraProjectionIsOrthographic(float m) { return ortho; }
float2 CloudHeightBounds() { return float2(100, 300); }
static float4 depths, transmittance, geometry;
static bool fog;
static const float3 color = float3(4, 0.5, 0.125);
float SceneRayDistance(float2 uv, out bool background) { background = scene == CloudTrace.x; return scene; }
float2 LoadDepth(int3 p) { ++reads.x; int i = p.x+2*p.y; return float2(geometry[i],depths[i]); }
float4 LoadCloud(int3 p) { ++reads.y; float t = transmittance[p.x+2*p.y]; return float4(color*(1-t),t); }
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
static const float4 SkySunDirection = float4(0,1,0,1);
static const float CloudSolarRadius = .00465;
static float sunScale;
int CloudSunIndex() { return 0; }
float CloudSunDepthScale() { return sunScale; }
float3 CameraRayOrigin(float2 uv, float3 eye, float m) { ++reads.z; return 0; }
float3 ReconstructPostProcessViewRayCommon(float2 uv) { return SkySunDirection.xyz; }
float3 CloudGapScattering(float3 o, float3 ray, float d, float opacity, float2 uv) { ++reads.w; return 0; }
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

# SV_Position identifies the exact tap at native scale even when interpolated UVs have roundoff.
NATIVE = [
    ('native cloud against empty sky', EDGE, MIX, 40, 1, (.25000012,.25), SKY, True),
    ('native clear against cloud', EDGE, MIX, 2000, 0, (.74999988,.25), SKY, True),
    ('native residual history', EDGE, (0,.75,0,.75), 2000, .25, (.75,.75), SKY, True),
    ('native partial transmission', (40,240,40,240), (0,.75,0,.75), 240, .25, (.75,.25), SKY, True),
    ('native thin', EDGE, (.99609375,1,.99609375,1), 40, .00390625, (.25,.75), SKY, True),
    ('native fog off', EDGE, MIX, 40, 1, (.25,.75), SKY, False),
]

# Real geometry missed by the reduced depth buffer would otherwise call MarchCloud.
# Name, full-resolution distance, camera Y, orthographic, debug, can skip reconstruction.
FOREGROUND = [
    ('near surface below layer', 12, 0, False, 0, True),
    ('near surface above layer', 99, 400, False, 0, True),
    ('touching cloud base', 100, 0, False, 0, False),
    ('inside layer', 12, 150, False, 0, False),
    ('reachable layer', 180, 0, False, 0, False),
    ('orthographic', 12, 0, True, 0, False),
    ('diagnostic output', 12, 0, False, 6, False),
]


def test_cloud_media_distance():
    media = (SHADERS / 'CloudMediaInFront.hlsli').read_text(encoding='utf-8-sig')
    composite = (SHADERS / 'CloudCompositePS.hlsl').read_text(encoding='utf-8-sig')
    body = composite[composite.index('float4 ApplyMediaInFrontOfCloud('):].replace('float4 main(', 'float4 Composite(')
    body = body.replace(' : SV_Target0', '').replace('CloudDepth.Load', 'LoadDepth')
    body = body.replace('CloudScatteringTransmittance.Load', 'LoadCloud')
    common = (SHADERS / 'CloudCommon.hlsli').read_text(encoding='utf-8-sig')
    i = common.index('float4 CloudTargetColor(')
    target = common[i:common.index('\n}', i)+2]
    lines = [INPUTS, media[media.index('float4 ApplyMediaInFrontOfCloudRay('):media.rindex('#endif')],
             PROBE, target, body, RUN]
    cases = [(case, 4, 4, 2000, 0, False, 0) for case in CASES]
    cases += [(case, 2, 1, 2000, 0, False, 0) for case in NATIVE]
    for name, scene, height, ortho, debug, skip in FOREGROUND:
        case = (name, EDGE, MIX, 60, 0 if skip else .25, CENTER, SKY, False)
        cases.append((case, 4, 0 if skip else 4, scene, height, ortho, debug))
    # The 2% distance filter alone still admits taps from just beyond the cloud base.
    edge = ('straddling the base', (100.5,)*4, (.75,)*4, 2000, 0, CENTER, (101,)*4, True)
    cases.append((edge, 4, 0, 99.5, 0, False, 0))
    # The dynamic Gaussian volume must clip to the real foreground pixel,
    # even if a reduced neighbor was close enough for the old bilateral filter.
    gaussian_first = len(cases)
    cases.append((('Gaussian foreground', (108,)*4, (.1,)*4, 60, .25, CENTER, (110,)*4, False),
                  4, 0, 109, 150, False, 0))
    cases.append((('Gaussian foreground ortho', (108,)*4, (.1,)*4, 60, .25, CENTER, (110,)*4, False),
                  4, 0, 109, 150, True, 0))
    for i, (case, size, _, scene, height, ortho, debug) in enumerate(cases):
        _, d, t, _, _, uv, g, fog = case
        lines.append(f'scene={scene}; PPCameraPos=float4(0,{height},0,1); ortho={int(ortho)}; gaussian={int(i>=gaussian_first)};')
        lines.append(f'CloudQuality=uint4(64,4,{debug},1);')
        lines.append(f'CloudExtent=float4({size},{size},2,2); reads=0; sunScale=1;')
        lines.append(f'depths=float4{d}; transmittance=float4{t}; geometry=float4{g}; fog={int(fog)};')
        lines.append(f'input.TexCoord=float2{uv}; input.Position.xy=floor(input.TexCoord*{size})+0.5;')
        lines.append(f'Results[{i}]=asuint(Composite(input)); Results[{len(cases)+i}]=reads;')
    # Nonzero legacy RGB at T=1 is not necessarily black, and still goes through
    # the production half-target color clamp. A near-unity T on the sun disc must NOT skip.
    direct = [(1,0,8), (0,5,8), (.25,6,8), (.99951171875,0,8), (.5,0,2)]
    for j,(alpha,debug,scale) in enumerate(direct):
        lines.append(f'reads=0; fog=false; CloudQuality.z={debug}; sunScale={scale};')
        lines.append(f'Results[{2*len(cases)+2*j}]=asuint(ApplyMediaInFrontOfCloud('
                     f'float4(70000,4,.125,{alpha}),.5,20,true));'
                     f'Results[{2*len(cases)+2*j+1}]=reads;')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018', '-WX', '-O3',
                        '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(i) for i, _ in stores) == list(range(2*(len(cases)+len(direct))))
    errors = []
    for index, values in stores:
        bits = [int(v) & 0xffffffff for v in re.findall(r'i32 (\S+?)(?:,|$)', values)]
        if int(index) >= 2*len(cases):
            j,lane = divmod(int(index)-2*len(cases),2)
            alpha,debug,scale = direct[j]
            if lane:
                active = int(debug == 0 and alpha != 1)
                assert bits == [0,0,active,active], (direct[j],bits)
            else:
                color = struct.unpack('4f',struct.pack('4I',*bits))
                target = alpha if debug else alpha**scale
                assert color[:3] == (65504,4,.125) and abs(color[3]-target)<2e-6, (direct[j],color)
            continue
        i = int(index) % len(cases)
        case, size, taps, _, _, _, debug = cases[i]
        name, _, _, distance, opacity, _, _, fog = case
        if int(index) >= len(cases):
            depth = 0 if size==2 and (opacity==0 or debug) else taps
            if bits[:2] != [depth,taps]:
                errors.append(f'{name}: read {bits[:2]} depth/color taps, expected {[depth,taps]}')
            continue
        actual = struct.unpack('4f', struct.pack('4I', *bits))
        t = 2 ** (-distance / 200) if fog and opacity > .001 else 1
        expected = tuple(opacity * (t*c + (1-t)*s) for c, s in zip((4,.5,.125),(.125,.25,.5))) + (1-opacity,)
        if not all(math.isclose(a, b, rel_tol=2e-5, abs_tol=1e-7) for a, b in zip(actual, expected)):
            errors.append(f'{name}: {actual} != {expected}')
    assert not errors, '\n'.join(errors)
    print(f'PASS: {len(cases)} cloud distance/texture-read and {len(direct)} HDR composite/identity cases')


if __name__ == '__main__':
    test_cloud_media_distance()
