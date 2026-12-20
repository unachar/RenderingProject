"""Check the four production far-fog terrain shadow taps against an independent Beer reference.
Set DXC to a Linux/Windows dxc executable. No engine or input textures are required.
"""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

DIR = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def body(source, signature):
    a = source.index(signature)
    return source[a:source.index('\n}', a) + 2]


def column(y0, y1, length, scale, density, s):
    # Double precision integral of sigma0 * exp(-max(height,0)/H), split at sea level.
    delta = y1 - y0
    split = -y0 / delta if delta else -1
    pts = [0, split, s] if 0 < split < s else [0, s]
    mass = 0
    for a, b in zip(pts, pts[1:]):
        h = y0 + delta * (.5 * (a + b))
        if h <= 0:
            mass += b-a
        else:
            k = delta * (b-a) / scale
            factor = -math.expm1(-abs(k))/abs(k) if k else 1
            mass += (b-a) * math.exp(-min(y0+delta*a, y0+delta*b)/scale) * factor
    return mass * density * length


def reference(case, cut):
    y0, y1, length, scale, density = case
    m0 = column(y0, y1, length, scale, density, cut)
    m = column(*case, 1)
    return math.exp(-m0) * (-math.expm1(-(m-m0))) / -math.expm1(-m)


def test_shaft_tail_transport():
    ps = (DIR / 'AtmosphereGBufferPS.hlsl').read_text(encoding='utf-8-sig')
    fog = (DIR / 'HeightFog.hlsli').read_text(encoding='utf-8-sig')
    # Exercise the shipped far-scene shadow loop, replacing only its actual shadow map with
    # world-space geometry: a wall shadows the segment through the indicated fraction.
    a = ps.index('float3 tailStart =', ps.index('float tailSceneVisibility ='))
    loop = ps[a:ps.index('outHasSunVisibility = true;', a)]
    probe = '''
static float4 HeightFogParams0;
static float blocker;
static uint taps;
float Shadow(float3 p) { ++taps; return p.x >= blocker ? 1.0 : 0.0; }
#define ComputeAtmosphereShadow(p,dir,typ,vp,params,layer,enabled,ml,map,sampler) Shadow(p)
'''
    for signature in ('float HeightFogExtinctionAt(', 'float HeightFogOpticalDepth('):
        probe += body(fog, signature) + '\n'
    if '#include "HeightFogShadowSampling.hlsli"' in ps:
        probe += '#include "HeightFogShadowSampling.hlsli"\n'
    probe += body(ps, 'float ShaftJitter(')
    probe += '''
RWStructuredBuffer<uint4> results : register(u0);
float run(float2 pixel, float y0, float y1, float lengthToEnd) {
    float3 marchStart = float3(0, y0, 0);
    float3 viewDir = float3(sqrt(max(1.0f-pow((y1-y0)/lengthToEnd,2),0.0f)), (y1-y0)/lengthToEnd, 0);
    float marchDistance=0, remaining=lengthToEnd, tailSceneVisibility=1;
''' + loop + '\nreturn tailSceneVisibility;\n}\n'
    # Uniform, rising, falling, crossing the clamp, almost horizontal and almost clear.
    cases = [(-2,-2,2000,200,.004), (250,250,2000,100,.032), (0,450,2000,170,.004),
             (450,0,2000,170,.004), (-100,300,1500,100,.012), (250,-100,2000,80,.006),
             (100,100.002,3500,90,.002), (700,0,2000,60,.000005), (-300,400,1000,40,.12),
             (1900,0,2400,20,.055), (0,1900,2400,20,.055), (0,10,8000,100,1.2), (0,1.2,30000,40,3.912), (1.2,0,30000,40,3.912)]
    cuts = (0, 1.3e-7, 5.5e-7, 5.9e-6, .01, .1, .375, .5, .75, .985, 1)
    worst = 0
    uniform_observed = None
    max_fully_lit_error = 0
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        for y0,y1,L,H,sigma in cases:
            pr = probe + '[numthreads(1,1,1)] void main(){\n'
            for i,cut in enumerate(cuts):
                bx = cut * math.sqrt(L*L-(y1-y0)**2)
                pr += f'HeightFogParams0=float4(1,{sigma:.12g},0,{H}); blocker={bx:.12g}; taps=0; float sum{i}=0;\n'
                for pix in range(9):
                    pr += f'sum{i}+=run(float2({pix%3},{pix//3}),{y0},{y1},{L});\n'
                pr += f'results[{i}]=uint4(asuint(sum{i}/9.0f), taps, 0, 0);\n'
            (tmp/'test.hlsl').write_text(pr+'}\n',encoding='utf-8')
            subprocess.run([os.getenv('DXC','dxc'), '-E','main','-T','cs_6_0','-HV','2018','-Ges','-WX','-I',str(DIR),'-Fo',str(tmp/'t.bin'),'-Fc',str(tmp/'t.ll'),str(tmp/'test.hlsl')],check=True)
            stores = dict((int(i),(struct.unpack('f', struct.pack('I', int(v) & 0xffffffff))[0],int(n)))
                for i,v,n in re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, i32 (-?\d+), i32 (\d+),', (tmp/'t.ll').read_text()))
            assert len(stores)==len(cuts), (y0,y1, re.findall(r"call void @dx.op.bufferStore.*", (tmp/"t.ll").read_text())[:2])
            for i,cut in enumerate(cuts):
                expected = reference((y0,y1,L,H,sigma),cut)
                result,taps = stores[i]
                assert taps == 36, taps  # 4 taps * 9 unique screen positions
                if cut==0:
                    max_fully_lit_error=max(max_fully_lit_error,abs(result-1))
                if (y0,y1,cut)==(-2,-2,.5):
                    uniform_observed = result
                worst = max(worst,abs(result-expected))
    print(f'{len(cases)*len(cuts)} sun visibility cases; worst absolute error {worst:.7f}, '
          f'fully lit error {max_fully_lit_error:.7g}; tau=8 half-wall {uniform_observed:.7f} vs {1/(1+math.exp(4)):.7f}.')
    # Nine pixels x four strata sample 36 equal-energy midpoint strata for a single hard boundary.
    assert worst <= .5/36 + .0002 and max_fully_lit_error<1e-6, worst


if __name__ == '__main__':
    test_shaft_tail_transport()
