"""DXC regression for cluster/meshlet Hi-Z footprints and short reads. Set DXC or use PATH."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'
DXC = os.environ.get('DXC', 'dxc')


def fixture():
    src = (SHADERS / 'MeshletCullingCommon.hlsli').read_text(encoding='utf-8-sig')
    start = src.index('bool OcclusionCullCached(')
    # Force only the probe loops to unroll so DXC can evaluate the real predicate without a GPU.
    predicate = src[start:src.index('\n}', start) + 2]
    # The fixtures use at most 11 mips and the production footprint is at most 2x2.
    predicate = predicate.replace('[loop]', '[unroll(11)]', 1).replace('[loop]', '[unroll(2)]')
    return '''
static float2 HiZSize;
static uint HiZMips, base;
static float Bias;
static float4 taps;
RWByteAddressBuffer Results : register(u0);
static uint3 expectedFirst;
static uint width;
// DXC keeps isfinite as a runtime intrinsic even for literals.
#define isfinite(x) ((asuint(x) & 0x7fffffffu) < 0x7f800000u)
static row_major float4x4 PreviousVP;
struct InstanceCullCache { bool StaticForOcclusion; };
struct TextureFixture {
    float Load(int3 p) {
        uint i = p.x - expectedFirst.x + (p.y - expectedFirst.y) * width;
        Results.Store4(base + (i + 1) * 16, uint4(p, 1u));
        return i == 0 ? taps.x : i == 1 ? taps.y : i == 2 ? taps.z : taps.w;
    }
};
static TextureFixture HiZ;
''' + predicate + '''
void Test(uint offset, uint2 extent, uint levels, float4 sphere, float4 depths,
          float bias, uint3 first, uint span, uint mode)
{
    HiZSize = extent;
    HiZMips = levels;
    Bias = bias;
    taps = depths;
    base = offset;
    expectedFirst = first;
    width = span;
    PreviousVP = mode == 2 ? float4x4(1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,.125,0)
                           : float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
    InstanceCullCache cache;
    cache.StaticForOcclusion = mode != 1;
    bool culled = OcclusionCullCached(sphere, cache);
    Results.Store4(offset, uint4(0, 0, 0, culled));
}
[numthreads(1,1,1)] void main() {
'''


def test_meshlet_hiz():
    calls, expected = [], []

    def case(extent='256,256', sphere='0,0,.5,0', first=(63, 63, 1), width=2,
             reads=4, culled=True, taps='1,1,1,1', bias=0, levels=9, mode=0):
        # One uint4 for the decision and up to four for the exact (x, y, mip) accesses.
        offset = len(calls) * 80
        x, y, mip = first
        expected.append((offset, 0, 0, 0, int(culled)))
        for i in range(reads):
            expected.append((offset + (i + 1) * 16, x + i % width, y + i // width, mip, 1))
        calls.append(f'Test({offset}, uint2({extent}), {levels}, float4({sphere}), float4({taps}), '
                     f'{bias}, uint3({x},{y},{mip}), {width}, {mode});\n')

    case()
    case('259,129', '.5,.125,.5,0', (96, 27, 1))
    case('3,511', '0,.5,.5,.055', (0, 3, 5), width=1, reads=2)
    case('513,5', '.25,-.25,.5,.1', (9, 0, 5), reads=2, levels=10)
    case('1919,1079', '.75,.25,.5,.0625', (11, 2, 7), levels=11)
    case('1920,1080', '.75,.25,.5,.0625', (12, 2, 7), levels=11)
    for mode, z in [(0, '.5'), (2, '.25')]:  # orthographic and reverse-Z perspective at depth 0.5
        for i in range(4):
            for depth, bias in [('0', 0), ('.5', 0), ('.5', -1), ('.625', .125), ('asfloat(0x7fc00000u)', 0),
                                ('asfloat(0x7f800000u)', 0)]:
                taps = ['1'] * 4
                taps[i] = depth
                case(sphere=f'0,0,{z},0', taps=','.join(taps), bias=bias, reads=i + 1, culled=False, mode=mode)
        case(sphere=f'0,0,{z},0', taps='.625,.625,.625,.625', bias=.124, mode=mode)
    # The halfway result rounds to .5 on subtraction; adding bias to nearest instead would cull.
    case(taps='asfloat(0x3f000001u),1,1,1', bias=2**-25, reads=1, culled=False)
    case(taps='2,2,2,2', bias=.5, reads=1, culled=False)  # preserve original 1.0 minimum initializer
    case(mode=1, reads=0, culled=False)  # stale history / moving instance
    case(mode=2, sphere='0,0,.125,.01', reads=0, culled=False)  # near plane
    case(sphere='1,0,.5,.01', reads=0, culled=False)  # viewport edge
    case(levels=1, reads=0, culled=False)  # no mip covers the expanded footprint in 2x2

    with tempfile.TemporaryDirectory() as tmp:
        probe, asm = Path(tmp) / 'probe.hlsl', Path(tmp) / 'probe.ll'
        probe.write_text(fixture() + ''.join(calls) + '}\n', encoding='utf-8')
        dxc = [DXC, '-WX', '-O3', '-E', 'main', '-Fo', Path(tmp) / 'test.dxil', '-Fc', asm]
        for shader in ('ClusterCullingCS', 'MeshletCullingCS'):
            subprocess.run([*dxc, '-T', 'cs_6_0', SHADERS / (shader + '.hlsl')], check=True)
            code = asm.read_text(encoding='utf-8')
            assert '@dx.op.textureLoad.' in code and '@dx.op.getDimensions(' not in code
        subprocess.run([*dxc, '-T', 'cs_6_5', probe], check=True)
        stores = re.findall(r'@dx.op.rawBufferStore\.i32\(.*?i32 (\d+), i32 undef, '
                            r'i32 (\d+), i32 (\d+), i32 (\d+), i32 (\d+),', asm.read_text(encoding='utf-8'))
        actual = sorted(tuple(map(int, fields)) for fields in stores)
    missing = sorted(set(expected) - set(actual))
    extra = sorted(set(actual) - set(expected))
    assert actual == expected, (len(expected), len(actual), missing[:3], extra[:3])
    print(f'PASS: 2 production shaders, {len(calls)} meshlet Hi-Z cases')


if __name__ == '__main__':
    test_meshlet_hiz()
