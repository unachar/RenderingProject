"""DXC folds real DXR candidate evaluation against instrumented buffer views. No GPU needed."""
import os
from pathlib import Path
import re
import subprocess
import tempfile


# Count HLSL calls, not hardware transactions. DXC may drop unused fields in specialized callers.
PROBE = """
static uint4 reads; // index loads, normal loads, UV loads, texture samples
static uint3 addresses; // three most recent vertex offsets
uint Word(uint offset) { return offset == 0 ? 1u : 0x00050003u + ((offset - 16u) / 4u) * 0x00040004u; }
struct Indices {
    uint unused;
    uint Load(uint a) { ++reads.x; return Word(a); }
    uint3 Load3(uint a) { ++reads.x; return uint3(Word(a), Word(a + 4), Word(a + 8)); }
};
struct Vertices {
    uint unused;
    uint3 Load3(uint a) {
        ++reads.y; addresses = uint3(addresses.yz, a - 12u);
        return asuint(float3(0, 0, 1));
    }
    uint2 Load2(uint a) {
        ++reads.z; addresses = uint3(addresses.yz, a - 24u);
        return asuint(float2(.75, 0));
    }
};
struct TextureView {
    uint unused;
    void GetDimensions(uint mip, out uint w, out uint h, out uint levels) { w = 4; h = levels = 1; }
    float4 Load(int3 p) { ++reads.w; return float4(1, 1, 1, p.x == 3 ? .75 : .25); }
};
struct Mesh {
    uint4 Layout, Flags;
    float4 BaseColor, Optical, Absorption, OpticalExtra;
    float4x4 NormalToWorld;
};
static Mesh GlassMeshes[1];
static Indices GlassIndices[1];
static Vertices GlassVertices[1];
static TextureView GlassTextures[1];
RaytracingAccelerationStructure Scene : register(t0);
#define RP_RAY_SHADOW_MATERIALS 1
#define GEOMETRY_GLASS_INCLUDED
#define RSM_SCENE Scene
#define RSM_INSTANCE_COUNT 1u
#define ByteAddressBuffer Indices
#include "RayShadowMaterial.hlsli"
RWStructuredBuffer<uint4> Result : register(u0);
void Check(uint id, uint mode, uint textured, uint stride, uint bits, uint first, uint geom, uint prim, uint modes) {
    reads = 0; addresses = 0;
    GlassMeshes[0].Layout = uint4(stride, bits, 32, first);
    GlassMeshes[0].Flags = uint4(0, textured, 2, 0);
    GlassMeshes[0].BaseColor = float4(1, 1, 1, .75);
    GlassMeshes[0].OpticalExtra = float4(0, 0, .5, mode);
    float3 tr = 1;
    bool hit = RayShadowEvaluateCandidate(0, geom, prim, float2(.25, .5), float3(0, 0, 1), modes, tr);
    Result[2 * id] = reads;
    Result[2 * id + 1] = uint4(addresses, hit ? 1 : 0);
}
[numthreads(1, 1, 1)] void main() {
"""


def test_ray_shadow_candidates():
    # (mode, texture, stride, index bits, base, geometry, primitive, enabled modes), loads, indices, opaque
    table = 0x800000
    cases = [
        ((2, 0, 32, 16, 16, 0, 0, 1), (0, 0, 0, 0), (), 1),
        ((2, 0, 48, 32, 16, table, 0, 3), (1, 0, 0, 0), (), 1),
        ((2, 1, 32, 16, 16, 0, 0, 3), (2, 0, 3, 1), (3, 5, 7), 1),
        ((2, 1, 32, 16, 18, 0, 0, 1), (2, 0, 3, 1), (5, 7, 9), 1),
        ((2, 1, 48, 16, 16, table, 0, 3), (3, 0, 3, 1), (9, 11, 13), 1),
        ((2, 1, 32, 32, 16, 0, 0, 3), (1, 0, 3, 1), (0x50003, 0x90007, 0xd000b), 1),
        ((2, 1, 48, 0, 0, 1, 0, 3), (0, 0, 3, 1), (3, 4, 5), 1),
        ((2, 1, 24, 32, 16, 0, 1, 1), (0, 0, 0, 1), (), 0),  # missing UV: sample (0, 0)
        ((3, 0, 48, 16, 18, 0, 1, 2), (2, 3, 0, 0), (11, 13, 15), 0),
        ((3, 1, 32, 16, 16, 0, 0, 3), (2, 3, 3, 1), (3, 5, 7), 0),
        ((7, 1, 24, 0, 0, 0, 1, 3), (0, 3, 0, 1), (3, 4, 5), 0),
        ((3, 1, 12, 32, 16, 0, 0, 3), (0, 0, 0, 1), (), 0),
        ((2, 0, 32, 16, 16, table, 1, 3), (1, 0, 0, 0), (), 0),  # remapped past end
        ((3, 1, 32, 16, 16, table, 0, 1), (0, 0, 0, 0), (), 0),
        ((2, 1, 32, 16, 16, table, 0, 2), (0, 0, 0, 0), (), 0),
    ]
    calls = ''.join(f'Check({i}, {", ".join(map(str, args))});\n' for i, (args, *_) in enumerate(cases))
    hlsl = Path(__file__).resolve().parents[1] / 'shader/hlsl'
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text(PROBE + calls + '}\n', encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'main', '-HV', '2021',
                        '-O3', '-I', hlsl, '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.rawBufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15,', asm)
    rows = {int(i): tuple(map(int, re.findall(r'i32 (-?\d+)', values))) for i, values in stores}
    assert len(rows) == 2 * len(cases)
    for i, (args, loads, indices, hit) in enumerate(cases):
        offsets = tuple(32 + j * args[2] for j in indices) or (0, 0, 0)
        assert rows[2 * i] == loads, (args, rows[2 * i], loads)
        assert rows[2 * i + 1] == (*offsets, hit), (args, rows[2 * i + 1], offsets, hit)
    print(f'PASS: {len(cases)} DXR shadow candidate address, attribute, texture and alpha cases')


if __name__ == '__main__':
    test_ray_shadow_candidates()
