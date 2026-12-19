"""Check actual near-sun HLSL quadrature against analytic uniform slabs and boxes (DXC)."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def body(source, signature):
    a = source.index(signature)
    code = source[a:source.index('\n}', a) + 2]
    # Bounds are part of the renderer contract: 4 layers and 32 near steps.
    code = code.replace('[loop] for (; i', '[unroll(32)] for (; i')
    code = code.replace('[loop] for (uint i =', '[unroll(32)] for (uint i =')
    return code.replace('[loop]', '[unroll(4)]')


def intervals(layers, origin, ray, limit, radius):
    spans = []
    for ymin, ymax in layers:
        span = [0, limit]
        faces = [(origin[1], ray[1], ymin, ymax, True)]
        if radius:
            faces.extend((origin[i], ray[i], -radius, radius, False) for i in (0, 2))
        for o, d, lo, hi, strict in faces:
            if d == 0:
                if not (lo < o < hi if strict else lo <= o <= hi):
                    span[1] = 0
            else:
                a, b = sorted(((lo-o)/d, (hi-o)/d))
                span = [max(span[0], a), min(span[1], b)]
        if span[1] > span[0]:
            spans.append(span)
    return spans


def vec(v):
    return 'float3(' + ','.join(f'{n:.12g}' for n in v) + ')'


def test_cloud_sun_near_clipping():
    src = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    probe = """
struct CloudLayerParameters { float4 Layer; };
static uint4 CloudQuality;
static float4 CloudLayers[4], CloudSimulation;
#define CloudLayer CloudLayers[0]
#define CloudShape float4(0,0,0,0.8)
#define CLOUD_SUN_NEAR_STEPS CloudQuality.y
static float CloudSampleFootprint;
bool CloudUsesGaussian() { return false; }
float2 CloudGaussianSpan(float3 p,float3 r,float limit) { return 0; }
float2 CloudGaussianPath(float3 p,float3 r,float2 span) { return 0; }
static uint taps;
static float farTau;
static float3 expectedFar;
CloudLayerParameters GetCloudLayer(uint i) { CloudLayerParameters p; p.Layer=CloudLayers[i]; return p; }
float CloudDensity(float3 p)
{
    ++taps;
    if(CloudSimulation.w > 1.5 && any(abs(p.xz) > -CloudSimulation.xy)) return 0;
    float sigma=0;
    [unroll] for(uint j=0;j<4;++j)
        if(j<CloudQuality.w && p.y>CloudLayers[j].x && p.y<CloudLayers[j].y) sigma+=0.125;
    return sigma;
}
float CloudSunOpticalDepth(float3 p,float3 sun,float diameter)
{
    return farTau + dot(abs(p-expectedFar),1) + abs(CloudSampleFootprint-0.7);
}
"""
    for sig in ('void SortCloudIntervalPair(', 'float2 ClipCloudSimulationAxis(', 'uint CloudIntervals(',
                'float CloudSunOpticalDepthSplit('):
        probe += body(src, sig) + '\n'
    probe += 'RWStructuredBuffer<uint4> results:register(u0);\n[numthreads(1,1,1)] void main(){\n'
    cases = []
    up = (0, 1, 0)
    for steps in (1, 2, 4, 8, 16, 32):
        for slabs in ([(-8, 1.5), (10, 12)], [(-8, 120)], [(1, 2), (10, 12), (13, 15), (16, 17)],
                      [(10, 12), (-8, 1.5)], [(60, 61), (60, 61)], [(120, 121)], []):
            cases.append((steps, slabs, (0,0,0), up, 100, 0))
        for limit in (0, 1.49, 1.5, 1.51, 9.99, 10, 10.01, 11.99, 12, 12.01):
            cases.append((steps, [(-8, 1.5), (10, 12)], (0,0,0), up, limit, 0))
        for origin, ray in (((9.75,1,0), (1,0,0)), ((10,1,0), (0,0,1)), ((10.25,1,0), (0,0,1)),
                            ((-12,1,9.875), (.8,0,.6)), ((0,2,0), (1,0,0)),
                            ((0,2.0001,0), (math.sqrt(1-0.0001**2),-.0001,0))):
            cases.append((steps, [(0,2)], origin, ray, 100, 10))
    if os.environ.get('CLOUD_SUN_FULL_SWEEP') != '1':
        # A small cross-section for fast ordinary test runs. The full sweep
        # crosses every geometry with all six quality levels.
        picks = [(0,0), (0,2), (0,7), (1,3), (1,6), (2,8), (2,9), (2,10),
                 (2,13), (2,14), (2,15), (2,17), (2,18), (2,19), (2,22),
                 (3,5), (4,4), (5,1)]
        cases = [cases[quality * 23 + geometry] for quality,geometry in picks]
    expected=[]
    header=probe
    blocks=[]
    for i,(n,layers,o,d,limit,radius) in enumerate(cases):
        near = intervals(layers,o,d,limit,radius)
        tau = sum(b-a for a,b in near)*.1
        full = sum(b-a for a,b in intervals(layers,o,d,200,radius))*.1
        union=[]
        for a,b in sorted(near):
            if union and a<=union[-1][1]:
                union[-1][1]=max(union[-1][1],b)
            else:
                union.append([a,b])
        max_taps = n+len(union)-1 if union else 0
        expected.append((tau,full,max_taps))
        probe = '{\n'
        for j,(a,b) in enumerate(layers):
            probe += f'CloudLayers[{j}]=float4({a},{b},1,1);\n'
        probe += f"""CloudQuality=uint4(0,{n},0,{len(layers)}); CloudSimulation=float4(-{radius},-{radius},1,{2 if radius else 0});
float3 o={vec(o)}, d={vec(d)}; expectedFar=o+{limit}*d; farTau={full-tau:.12g};
taps=0; CloudSampleFootprint=0.7; float nearDepth;
float total=CloudSunOpticalDepthSplit(o,d,{limit},0.0093,nearDepth);
results[{i}]=uint4(asuint(nearDepth),asuint(total),taps,asuint(CloudSampleFootprint)); }}
"""
        blocks.append(probe)
    stores=[]
    # Separate small shaders so DXC's constant folding does not have to
    # inline every quality/geometry permutation into one enormous entry point.
    with tempfile.TemporaryDirectory() as tmp:
        p=Path(tmp)
        for start in range(0,len(blocks),8):
            max_steps=max(case[0] for case in cases[start:start+8])
            shader=header.replace('[unroll(32)]', f'[unroll({max_steps})]')+''.join(blocks[start:start+8])+'}'
            (p/'probe.hlsl').write_text(shader,encoding='utf-8')
            subprocess.run([os.environ.get('DXC','dxc'),'-T','cs_6_0','-E','main','-HV','2018','-WX','-O3',
                            '-Fo',p/'out.dxil','-Fc',p/'out.ll',p/'probe.hlsl'],check=True)
            asm=(p/'out.ll').read_text()
            stores.extend(re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)',asm))
    assert len(stores)==len(expected), (len(stores),len(expected))
    worst=0
    for index,raw in stores:
        i=int(index)
        bits=[int(v) & 0xffffffff for v in re.findall(r'i32 (-?\d+)',raw)]
        near,total,_,foot=struct.unpack('4f',struct.pack('4I',*bits))
        tau,full,max_taps=expected[i]
        worst=max(worst,abs(near-tau),abs(total-full))
        assert math.isclose(near,tau,rel_tol=1e-5,abs_tol=2e-4), (cases[i],near,tau)
        assert math.isclose(total,full,rel_tol=1e-5,abs_tol=2e-4), (cases[i],total,full)
        assert bits[2]<=max_taps and math.isclose(foot,.7,abs_tol=1e-6), (cases[i],bits[2],max_taps,foot)
    print(f'PASS: {len(expected)} near/split cases, max absolute optical-depth error {worst:.6g}')


if __name__=='__main__':
    test_cloud_sun_near_clipping()
