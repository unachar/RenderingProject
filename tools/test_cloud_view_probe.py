"""DXC-fold the production coarse/fine view walk with scripted cloud densities. No GPU required."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

# One bit per view sample. An upper-bound hit may still erode to zero.
PROBE = """
static uint upperMask, detailMask, evaluations;
static float CloudSampleFootprint;
static uint4 CloudQuality;
float CloudFootprintAtDistance(float2 spread, float d) { return d; }
float2 CloudDensityPair(float3 p, bool detail, bool probe)
{
    uint bit = 1u << uint(p.x);
    ++evaluations;
    return float2((upperMask & bit) != 0, ((detail ? detailMask : upperMask) & bit) != 0);
}
float CloudDensityLod(float3 p, bool detail) { return CloudDensityPair(p, detail, false).y; }
float CloudDensity(float3 p) { return CloudDensityLod(p, true); }
RWStructuredBuffer<uint4> Results : register(u0);
uint4 walk(uint sampleCount, uint upper, uint actual, bool allowSkipping, uint debug, uint layers, uint stop)
{
    upperMask = upper;
    detailMask = actual;
    evaluations = 0;
    CloudQuality = uint4(sampleCount, 1, debug, layers);
    uint steps = 0, accepted = 0, sequence = 0;
    float intervalStart = 0, offset = 0, fineStep = 1;
    float3 origin = 0, ray = float3(1,0,0);
    float2 pixelSpread = 0;
"""
TAIL = """
            accepted |= 1u << sampleIndex;
            sequence = sequence * 33u + sampleIndex + 1u;
            if (sampleIndex == stop) break;
            ++sampleIndex;
        }
    return uint4(accepted, sequence, steps, evaluations);
}
[numthreads(1,1,1)] void main() {
"""


def cases():
    for n in (1, 4, 5, 8, 9, 13, 17):
        # First sample occupied; all empty; last sample in the short tail.
        for mask in (1, 0, 1 << (n - 1)):
            yield n, mask, mask, 1, 0, 1, 32
    for layers in (1, 4):
        for upper, actual in ((0x12, 0x12), (0x12, 0x02), (0x1111, 0x1000), (0x1881, 0x1881)):
            for skip, debug, stop in ((1, 0, 32), (0, 0, 32), (1, 3, 32), (1, 0, 1)):
                yield 13, upper, actual, skip, debug, layers, stop


def reference(n, upper, actual, skip, debug, layers, stop):
    # Original walk: probe every fourth point, rewind three on a hit, return
    # to coarse search after six empty samples. Record logical visits separately.
    probes, fine_visits = [], []
    hits = sequence = i = empty = rewind = 0
    coarse = skip
    while i < n:
        if coarse:
            probes.append(i)
            if debug != 3 and not upper & (1 << i):
                coarse = i + 4 < n
                i += 4 if coarse else 1
                rewind = 3
                continue
            i -= rewind
            coarse = rewind = empty = 0
        fine_visits.append(i)
        if debug == 3 or actual & (1 << i):
            hits |= 1 << i
            sequence = (33 * sequence + i + 1) & 0xffffffff
            if i == stop:
                break
            empty = 0
        else:
            empty += 1
            coarse = skip and empty >= 6
        i += 1
    steps = len(probes) + len(fine_visits)
    # Only a hit actually reached again by the fine walk saves an evaluation.
    reused = sum(i in fine_visits and (debug == 3 or bool(upper & (1 << i))) for i in probes)
    return hits, sequence, steps, steps - reused if layers == 1 or debug == 3 else steps


def test_cloud_view_probe():
    source = (SHADERS / 'CloudCommon.hlsli').read_text(encoding='utf-8-sig')
    medium = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    threshold = next((s for s in medium.splitlines() if s.startswith('static const float kCloudViewDensityThreshold')), '')
    start = source.index('uint sampleIndex = 0;', source.index('CloudOutput MarchCloudRay('))
    body = source[start:source.index('float heightFraction =', start)]
    # A fixed upper bound lets DXC fold loops containing multiple continue paths.
    body = re.sub(r'\[loop\] while \(sampleIndex < sampleCount\)\s*\{',
                  '[unroll] for (uint j = 0; j < 32; ++j) { if (sampleIndex >= sampleCount) break;', body)
    checks = list(cases())
    lines = [threshold, PROBE, body, TAIL]
    for i, args in enumerate(checks):
        lines.append(f'Results[{i}] = walk{args};')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018',
                        '-WX', '-O3', '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(i) for i, _ in stores) == list(range(len(checks)))
    for index, values in stores:
        case = checks[int(index)]
        actual = tuple(int(v) & 0xffffffff for v in re.findall(r'i32 (-?\d+)', values))
        assert actual == reference(*case), (case, actual, reference(*case))
    print(f'PASS: {len(checks)} view walks preserve order, logical steps and density evaluation counts')


if __name__ == '__main__':
    test_cloud_view_probe()
