"""DXC-folded cloud splat kernel vs independent double precision quadrature.

DXC=/path/to/dxc python3 tools/test_cloud_gaussian4d_kernel.py
Runs without a GPU. This verifies shader math, not draw/composite performance.
"""
import math
import os
from pathlib import Path
import random
import re
import struct
import subprocess
import tempfile


HLSL = Path(__file__).resolve().parents[1] / 'shader' / 'hlsl'
STORE = re.compile(r'@dx\.op\.bufferStore\.i32\(i32 \d+, [^,\n]+, i32 (\d+), i32 (?:undef|0), '
                   r'i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i32 (-?\d+), i8 15\)')


def vec(v):
    return 'float%d(%s)' % (len(v), ','.join('%.10g' % x for x in v))


def f32(bits):
    return struct.unpack('<f', struct.pack('<I', int(bits) & 0xffffffff))[0]


def reference(o, d, span):
    lo, hi = span
    if hi <= lo:
        return 0, 0
    # Restrict quadrature to independently solved ellipsoid roots. Eval in world units.
    axes = [0.6, 2., 3.]
    u = [x/s for x, s in zip(o, axes)]
    v = [x/s for x, s in zip(d, axes)]
    a, b, c = sum(k*k for k in v), sum(x*y for x,y in zip(u,v)), sum(k*k for k in u)-16
    det = b*b-a*c
    if det <= 0:
        return 0, 0
    lo = max(lo, (-b-math.sqrt(det))/a)
    hi = min(hi, (-b+math.sqrt(det))/a)
    if hi <= lo:
        return 0, 0
    s = sm = 0
    n = 512
    for j in range(n+1):
        t = lo + (hi-lo)*j/n
        w = (1 if j in (0,n) else 4 if j%2 else 2) * math.exp(-.5*sum((x+t*y)**2 for x,y in zip(u,v)))
        s += w
        sm += t*w
    return .7*(hi-lo)*s/(3*n), sm/s


def main():
    rng = random.Random(9125)
    records = []
    source = ['#include "CloudGaussian4D.hlsli"', 'RWBuffer<uint4> Out;', '[numthreads(1,1,1)] void main(){',
              'CloudGaussianLobe l = {float3(0,0,0), float3(.6,2,3), .7};']
    def emit(expression, reference_values):
        source.append(f'Out[{len(records)}]=asuint({expression});')
        records.append(reference_values)

    cases = [
        ((0,0,-15),(0,0,1),(0,40)), ((0,0,-15),(0,0,1),(16,18)),
        ((0,0,0),(1,0,0),(2.1,2.101)), ((0,0,0),(1,0,0),(-2.39,-2.25)),
        ((.1,1.,3),(0,0,1),(1,1)), ((2.401,0,0),(0,0,1),(0,80)),
        ((2.399,0,-15),(0,0,1),(0,40)), ((0,0,0),(0,1,0),(0,10))]
    for _ in range(96):
        o = [rng.uniform(-1.8,1.8),rng.uniform(-6,6),rng.uniform(-9,9)]
        d = [rng.uniform(-1,1) for _ in range(3)]
        mag = math.sqrt(sum(x*x for x in d)); d = [x/mag for x in d]
        lo = rng.uniform(0,3)
        cases.append((o,d,(lo, lo+rng.choice((.008,.17,3.2,30)))))
    for o,d,span in cases:
        mass,mean = reference(o,d,span)
        q2 = sum((v/s)**2 for v,s in zip(o,(.6,2.,3.)))
        peak = .7*math.exp(-.5*q2) if q2<16 else 0
        emit(f'float4(CloudGaussianLine(l,{vec(o)},{vec(d)},{vec(span)}),CloudGaussianDensity(l,{vec(o)}),0)',
             (mass,mean,peak,0))

    for seed in (0,65535):
        for i in range(16):
            for t in (0,17,47.5,80.25,127.75):
                def at(time):
                    return f'CloudGaussianAt({i},float4(200,500,.75,1),0,float4(1,{time},1000,{seed}))'
                source.append(f'{{ CloudGaussianLobe x={at(t)}, y={at(t+128)};')
                # Floating wrap and patch bounds are not properties of a static 3D overlay.
                emit('float4(length(x.center-y.center),x.peak-y.peak,'
                     'all(abs(x.center.xz)+4*x.sigma.xz <= 500) && x.center.y-4*x.sigma.y >=200 && '
                     'x.center.y+4*x.sigma.y <=500, CloudGaussianDensity(x,x.center)-x.peak)', (0,0,1,0))
                source.append('}')
    # A static 3D approximation could wrap continuously too. Require actual
    # space/time covariance (centre motion), an evolving temporal marginal,
    # and zero contribution at the record's nearest-epoch handoff.
    for i in range(16):
        def at(t):
            return f'CloudGaussianAt({i},float4(20,240,.6,1),0,float4(1,{t},3200,3701))'
        source.append(f'{{ CloudGaussianLobe x={at(8*i)}, y={at(8*i+8)}, z={at(8*i+64)};')
        emit('float4(length(x.center-y.center) > 0.5, x.peak > y.peak, z.peak, '
             'CloudGaussianDensity(x,x.center+float3(4.1*x.sigma.x,0,0)))', (1,1,0,0))
        source.append('}')
    for layer, param, index in [
        ((1,2,1,1),(0,0,100,42),0), ((1,1,1,1),(1,0,100,42),0),
        ((1,2,0,1),(1,0,100,42),0), ((1,2,1,0),(1,0,100,42),0),
        ((1,2,1,1),(1,0,0,42),0), ((1,2,1,1),(1,0,100,42),16)]:
        source.append(f'{{CloudGaussianLobe empty=CloudGaussianAt({index},{vec(layer)},0,{vec(param)});')
        emit('float4(empty.peak,CloudGaussianDensity(empty,0),'
             'CloudGaussianLine(empty,0,float3(1,0,0),float2(0,100)))', (0,0,0,0))
        source.append('}')
    for weight in (0,2.0,3.5,3.999,4.0,6.0):
        q = min(max(4-weight,0),1.)
        emit(f'float4(Gaussian4DTemporalWeight({weight}),Gaussian4DTemporalWeight(-{weight}),0,0)',
             (math.exp(-.5*weight*weight)*q*q*(3-2*q),)*2+(0,0))

    with tempfile.TemporaryDirectory(prefix='cloud4d-kernel-') as tmp:
        cpp = Path(tmp)/'check.hlsl'; ir=Path(tmp)/'check.ll'
        cpp.write_text('\n'.join(source+['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC','dxc'),'-I',str(HLSL),'-E','main','-T','cs_6_0','-O3',
                        '-Ges','-WX','-Fc',str(ir),'-Fo',str(Path(tmp)/'check.dxil'),str(cpp)],check=True)
        stores = STORE.findall(ir.read_text())
    assert len(stores)==len(records) and len({int(row[0]) for row in stores})==len(records)
    for row in stores:
        idx = int(row[0]); got = list(map(f32,row[1:]))
        for j,(x,y) in enumerate(zip(got,records[idx])):
            assert math.isclose(x,y,rel_tol=8e-5,abs_tol=(.00012 if j==1 else 4e-6)), (idx,j,x,y)
    print(f'PASS: {len(records)} DXIL-folded probes; {len(cases)} clipped ray/point quadratures; no GPU execution.')


if __name__ == '__main__':
    main()
