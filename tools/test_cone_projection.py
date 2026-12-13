"""Constant-fold the production cone tests and compare with clip-space winding. Set DXC or use PATH."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'
DXC = os.environ.get('DXC', 'dxc')


def block(shader, declaration):
    source = (SHADERS / shader).read_text(encoding='utf-8')
    start = source.index(declaration)
    return source[start:source.index('\n}', start) + 2]


def fixture():
    mesh = 'MeshletCullingCommon.hlsli'
    vg = 'VirtualGeometryTraversalCS.hlsl'
    predicates = '\n'.join([block(mesh, 'struct InstanceCullCache') + ';',
                            block(vg, 'struct VGInstanceCullCache') + ';',
                            block(mesh, 'InstanceCullCache BuildInstanceCullCache'),
                            block(vg, 'VGInstanceCullCache BuildVGInstanceCullCache'),
                            block(mesh, 'bool ConeCullCached'), block(vg, 'bool ConeCullCached')])
    return '''
#include "MeshletCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
#include "MeshNodeCulling.hlsli"
static row_major float4x4 VP;
static float4 Camera;
static uint OrthographicProjection, EnableCone;
static const uint MaterialCount = 1, EnableOcclusion = 0, TemporalPhase = 0;
// Stand-in for a single opaque material without displacement.
struct FixtureMaterial { uint Load(uint offset) { return 0; } };
static FixtureMaterial Materials;
float4 LoadSceneDisplacement(FixtureMaterial mat, uint index) { return 0; }
RWByteAddressBuffer Results : register(u0);
''' + predicates + '''
void Test(uint offset, float4x4 pose, bool ortho, float x, float3 axis, float cutoff, float radius, bool allowed,
          float projectionScale = .25, float clipW = 1, float scaleX = 1)
{
    Camera = pose[3];
    OrthographicProjection = ortho;
    float4x4 view = transpose(pose);
    view[0].w = view[1].w = view[2].w = 0;
    view[3].xyz = -mul(Camera.xyz, (float3x3)view);
    // The same LH reverse-Z cameras and jitter rows as CameraSystem, including translated eyes.
    float4x4 proj = ortho ? float4x4(.25,0,0,0, 0,.25,0,0, 0,0,-.001,0, .002,-.001,1.0001,1)
                          : float4x4(.5,0,0,0, 0,.5,0,0, .002,-.001,0,1, 0,0,.1,0);
    if (ortho)
    {
        proj[0].x = proj[1].y = projectionScale;
    }
    VP = mul(view, proj);
    if (ortho) VP[3].w = clipW;
    EnableCone = allowed;
    GPUInstanceData instance = (GPUInstanceData)0;
    instance.World = pose;
    instance.World[0] *= scaleX;
    instance.World[3] = mul(float4(x,0,2,1), pose);
    MeshletBounds bounds = (MeshletBounds)0;
    bounds.ConeAxis = axis;
    bounds.ConeCutoff = cutoff;
    VirtualGeometryGPUCluster cluster = (VirtualGeometryGPUCluster)0;
    cluster.Cone = float4(axis, cutoff);
    InstanceCullCache m = BuildInstanceCullCache(instance);
    VGInstanceCullCache v = BuildVGInstanceCullCache(instance);
    bool mesh = ConeCullCached(bounds, float4(instance.World[3].xyz, radius), instance, m);
    bool vg = ConeCullCached(cluster, instance, v);
    // A triangle with the given normal, projected through the real primitive-facing predicate.
    float4x4 wvp = mul(instance.World, VP);
    bool back = MeshNodeBackFacing(mul(float4(0,-.0625,0,1), wvp), mul(float4(0,.0625,0,1), wvp),
                                  mul(float4(-axis.z*.0625,0,axis.x*.0625,1), wvp));
    Results.Store3(offset, uint3(mesh, vg, clipW == 1 && back));
}
[numthreads(1,1,1)] void main() {
'''


def test_cone_projection():
    # Off-axis triangles facing the viewer in orthographic but not perspective, and vice versa.
    # Last three columns: expected meshlet, virtual cluster, and primitive rejection.
    cases = [
        ('true, 3, float3(.8,0,-.6), .0001, .125, true', '000'),
        ('true, 3, float3(-.8,0,.6), .0001, .125, true', '111'),
        ('false, 3, float3(.8,0,-.6), .0001, .125, true', '111'),
        ('false, 3, float3(-.8,0,.6), .0001, .125, true', '000'),
        ('true, 3, float3(.8,0,.6), .7, .125, true', '001'),   # cone straddles silhouette
        ('true, 3, float3(.8,0,.6), .5, .125, true', '111'),
        ('true, 3, float3(.8,0,.6), .6, .125, true', '001'),   # exactly on the boundary
        ('true, 3, float3(.8,0,.6), .5999, .125, true', '001'),
        ('true, 0, float3(0,0,1), 0, .125, true, 0', '001'),   # singular projection
        ('true, 0, float3(0,0,1), 0, .125, true, 1e-9', '001'),
        ('true, 0, float3(0,0,0), 0, .125, true', '001'),      # degenerate cone axis
        ('true, 0, float3(0,0,1e-8), 0, .125, true', '001'),
        ('true, 0, float3(0,0,1), 0, .125, true, .25, 0', '000'),
        ('true, 0, float3(0,0,1), 0, .125, true, .25, -1', '000'),
        ('true, 0, float3(0,0,1), 0, .125, true, .25, asfloat(0x7f800000u)', '000'),
        ('true, 0, float3(0,0,1), 0, .125, true, .25, asfloat(0x7fc00000u)', '000'),
        ('true, 0, float3(0,0,-1), 0, .125, true, .25, 1, -1', '001'),  # mirrored
        ('true, 0, float3(0,0,1), 0, .125, true, .25, 1, 2', '001'),    # nonuniform
        ('true, 0, float3(0,0,1), 1, .125, true', '001'),      # disabled cone
        ('true, 0, float3(0,0,1), 0, .125, false', '001'),     # instance veto
        ('false, 3, float3(.8,0,-.6), .0001, 1.5, true', '011'),  # sphere guard vs apex
    ]
    poses = ['1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1',
             '0,0,-1,0, 0,1,0,0, 1,0,0,0, -5,9,2,1',
             '1,0,0,0, 0,0,-1,0, 0,1,0,0, -7,4,-8,1',
             '.8,0,-.6,0, 0,1,0,0, .6,0,.8,0, 0,0,0,1']
    calls = []
    for pose in poses:
        for args, _ in cases:
            calls.append(f'Test({12 * len(calls)}, float4x4({pose}), {args});\n')
    with tempfile.TemporaryDirectory() as tmp:
        probe, asm = Path(tmp) / 'probe.hlsl', Path(tmp) / 'probe.ll'
        probe.write_text(fixture() + ''.join(calls) + '}\n', encoding='utf-8')
        dxc = [DXC, '-O3', '-WX', '-I', SHADERS, '-Fo', Path(tmp) / 'test.dxil']
        for shader, entry, profile in [('MeshletCullingCS.hlsl', 'main', 'cs_6_0'),
                                       ('ClusterCullingCS.hlsl', 'main', 'cs_6_0'),
                                       ('VirtualGeometryTraversalCS.hlsl', 'Traverse', 'cs_6_5')]:
            subprocess.run([*dxc, SHADERS / shader, '-T', profile, '-E', entry], check=True)
        subprocess.run([*dxc, probe, '-T', 'cs_6_5', '-E', 'main', '-Fc', asm], check=True)
        stores = re.findall(r'@dx.op.rawBufferStore\.i32\(.*?i32 (\d+), i32 undef, i32 ([01]), i32 ([01]), i32 ([01]),',
                            asm.read_text(encoding='utf-8'))
        results = {int(offset): mesh + vg + back for offset, mesh, vg, back in stores}
    assert len(results) == len(calls), f'Expected {len(calls)} folded stores, got {len(results)}'
    failures = [(call, results[12*i], cases[i % len(cases)][1]) for i, call in enumerate(calls)
                if results[12*i] != cases[i % len(cases)][1]]
    assert not failures, (len(failures), failures[:2])
    print(f'PASS: 3 production shaders; {len(calls)} cone and winding cases')


if __name__ == '__main__':
    test_cone_projection()
