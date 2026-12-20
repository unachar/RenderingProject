"""Check production cloud detail filters against unpruned reference math and count detail texture reads.
DXC constant-folds finite coordinate-dependent replacement texels; no device or frame-rate claim.
"""
import itertools
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def sample(uv):
    a = .125 * uv[0] + .25 * uv[1] + .0625 * uv[2] + .21875
    return .25 + .5 * (a - math.floor(a))


def sat(v):
    return min(1., max(0., v))


def mix(a, b, t):
    return a + (b - a) * t


def expected(pos, frequency, footprint, erosion, upper):
    # Independent density tail: always evaluate both unpruned octaves.
    x, y, z = pos
    h = y / 8.
    base = (x / 16. - .25, y / 16., z / 16. - .125)
    a = sample([v * .58 for v in base])
    b = sample([v * .43 + bias for v, bias in zip(base, (.37, .71, .53))])
    warp = (a - .5, (a - b) * .65, b - .5)
    broad = sample([base[i] * .17 + base[(i+2) % 3] * .07 for i in range(3)]) - .5
    uv = [v * frequency + shift for v, shift in zip(pos, (-.125, 0., .25))]
    large_sim = sample(uv)
    small_sim = sample([v*2.83 + bias for v, bias in zip(uv, (.31, .57, .13))])
    uv = [u + w * .14 + broad * k for u, w, k in zip(uv, warp, (-.37, .21, .53))]
    raw = sample(uv)
    fine = sample([uv[(i+2) % 3] * 2 + warp[(i+1) % 3] * .23 for i in range(3)])
    vis = lambda octave: sat(1.5 - .5 * (footprint * frequency * octave * 32))
    if vis(2) > 0 and erosion > 0:
        raw = sat(raw + (fine - .5) * .42 * vis(2))
    raw = mix(.5, raw, vis(1))
    modifier = mix(raw, 1-raw, sat(h * 3.5))
    shape = upper / 1.75
    density = sat(shape - modifier * erosion * (1-shape)) * 1.75
    distance = .7 * mix(.5, large_sim, vis(1)) + .3 * mix(.5, small_sim, vis(2.83))
    billow = sat((.75 - distance) / .6)
    logical = (3 + (erosion != 0 and vis(1)>0) + (erosion>0 and vis(2)>0),
               int(vis(1)>0) + (vis(2.83)>0))
    return density, billow, logical


def fixture(src):
    def body(sig):
        i = src.index(sig)
        f = src[i:src.index('\n}', i)+2]
        return re.sub(r'CloudDetailNoise\.SampleLevel\(CloudWrap, (.*?), 0\)', r'Texel(\1)', f)

    return ('''
#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#include "CloudMedium.hlsli"
static uint reads;
float Texel(float3 uv) {
    ++reads;
    return .25 + .5*frac(dot(uv,float3(.125,.25,.0625))+.21875);
}
#define CloudUsesGaussian() false
#define CloudUsesSimulation() false
#define CloudSolidNoise(p) .6
#define CloudEvolution float4(0,0,0,0)
''' + body('float2 CloudRaymarchLayerDensityPair(').replace('CloudRaymarchLayerDensityPair(', 'Procedural(') + '\n' +
            body('float CloudSimulationBillows(').replace('CloudSimulationBillows(', 'Billows(') + '''
RWStructuredBuffer<uint4> result : register(u0);
uint4 probe(float3 pos, float frequency, float footprint, float erosion) {
    CloudLayerParameters l;
    l.Layer = float4(0,8,.75,1.75);
    l.Wind = float4(.25,.125,.125,-.25);
    l.Shape = float4(.0625,frequency,erosion,1);
    CloudSampleFootprint = footprint;
    reads = 0;
    float2 density = Procedural(pos,l,0,true,false);
    uint proceduralReads = reads;
    reads = 0;
    float sim = Billows(pos,l);
    return uint4(asuint(density.x),asuint(density.y),asuint(sim),proceduralReads*16+reads);
}
[numthreads(1,1,1)] void main() {
''')


def test_cloud_noise_band_work():
    positions = [(-6.25, .5, 12.75), (4.375, 3.125, -7.5), (3.25, 7.25, 2.5)]
    # Both sides of all octave cutoffs, including the exact zero-weight threshold.
    footprints = [0, 1, 3/2.83-1e-4, 3/2.83+1e-4, 1.5-1e-4, 1.5, 1.5+1e-4, 2.5, 3-1e-4, 3, 3+1e-4, 40]
    cases = list(itertools.product(positions, [.03125], footprints, [0, .45, 1]))
    cases += [(positions[1], 0., 40., .45), (positions[2], .0625, 1.5, .45)]
    base = fixture((SHADERS/'CloudMedium.hlsli').read_text(encoding='utf-8-sig'))
    shader = base + ''.join(f'result[{i}]=probe(float3{pos},{f:.10g},{p:.10g},{e:.10g});\n'
                            for i, (pos, f, p, e) in enumerate(cases)) + '}'
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        (tmp/'probe.hlsl').write_text(shader, encoding='utf-8')
        subprocess.run([os.environ.get('DXC','dxc'), '-T','cs_6_0','-E','main','-HV','2018','-WX','-O3',
                        '-I',SHADERS,'-Fo',tmp/'probe.dxil','-Fc',tmp/'probe.ll',tmp/'probe.hlsl'],check=True)
        asm = (tmp/'probe.ll').read_text()
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert len(stores) == len(cases)
    observed = []
    for index, words in stores:
        a, b, c, reads = [int(v) for v in re.findall(r'i32 (-?\d+)', words)]
        upper, density, billow = [struct.unpack('f',struct.pack('I',n & 0xffffffff))[0] for n in (a,b,c)]
        case = cases[int(index)]
        want_density, want_billow, budget = expected(*case, upper)
        assert upper > 0 and abs(density-want_density) < 2e-6 and abs(billow-want_billow) < 2e-6, (
            case, density, want_density, billow, want_billow)
        observed.append((case, divmod(reads,16), budget))
    missed = [(c, got, want) for c, got, want in observed if got != want]
    assert not missed, (len(missed), missed[:3])
    print(f'PASS: {len(cases)} cloud noise probes preserve unpruned density/billows; '
          'procedural detail taps 0–2; simulation billow taps 0–2')


if __name__ == '__main__':
    test_cloud_noise_band_work()
