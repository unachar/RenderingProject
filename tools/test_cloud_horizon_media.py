"""DXC-fold real cloud fog bounds, sky classification and optical depth. Set DXC or add dxc to PATH."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

# Signal channels: R = real height-fog transmission, G = fog length,
# B = distance sent to aerial perspective, A = scene clipping distance.
INPUTS = """
static const float4 CloudExtent = 1, CloudTrace = float4(100000,0,1,1), CloudQuality = 0;
static const float4 PPCameraPos = 0, HeightFogParams2 = float4(30,2508,1.11,1);
static const float4 HeightFogParams0 = float4(1,3.912/50000,759.1,2000);
static float4 HeightFogParams4;
static float tag, z, scene;
#define PPInvViewProjection 0
float4 MaterialAt(int3 p) { return tag; }
float DepthAt(int3 p) { return z; }
float3 CameraRayOrigin(float2 uv, float3 p, float m) { return 0; }
float3 ReconstructPostProcessWorldPositionCommon(float2 uv,float depth) { return float3(scene,0,0); }
"""
MEDIA = """
struct HeightFogRayLighting { float dummy; };
HeightFogRayLighting HeightFogPrepareRayLighting(float3 p,float3 d) { return (HeightFogRayLighting)0; }
void HeightFogIntegrateAnalytic(HeightFogRayLighting lighting, float3 p, float3 ray, float len,
                                inout float3 scatter, inout float t)
{
    float h = p.y - HeightFogParams0.z;
    t = exp(-HeightFogOpticalDepth(h,h+ray.y*len,len));
    scatter = float3(0,len,0);
}
float4 SampleAerialPerspective(float3 ray, float distance) { return float4(0,0,distance,1); }
float4 CombineHeightFogAndAerial(float3 scatter, float t, float4 aerial) { return float4(scatter+aerial.rgb,t); }
RWStructuredBuffer<uint4> Results : register(u0);
"""
PROBE = """
uint4 probe(float material, float depth, float geometry, float skyStart, float height, float slope, float distance)
{
    tag = material; z = depth; scene = geometry;
    HeightFogParams4 = float4(1,100,skyStart,0);
    bool sky;
    float clipDistance = SceneRayDistance(float2(0.5,0.5),sky);
    float3 ray = float3(sqrt(1-slope*slope),slope,0);
    float4 color = ApplyMediaInFrontOfCloudRay(float4(1,0,0,0),float3(0,height,0),ray,distance,sky);
    return asuint(float4(color.rgb,clipDistance));
}
[numthreads(1,1,1)] void main() {
"""


def function(file, signature):
    shader = (SHADERS / file).read_text(encoding='utf-8-sig')
    start = shader.index(signature)
    return shader[start:shader.index('\n}', start)+2]


def test_cloud_horizon_media():
    scene = function('CloudCommon.hlsli', 'float SceneRayDistance(')
    scene = scene.replace('CloudSceneMaterial.Load', 'MaterialAt').replace('CloudSceneDepth.Load', 'DepthAt')
    lines = [INPUTS, function('HeightFog.hlsli', 'bool HeightFogEnabled('),
             function('HeightFog.hlsli', 'float HeightFogOpticalDepth('), MEDIA, scene,
             function('CloudMediaInFront.hlsli', 'float4 ApplyMediaInFrontOfCloudRay('), PROBE]
    expected = []
    # Negative material = environment mesh. Reversed depth 0 = clear. The last two
    # are real objects, including one beyond the trace limit (same depth as sky).
    for material, depth, geometry in [(-1, .5, 400), (0, 0, 0), (0, .5, 90000), (0, .5, 120000)]:
        sky = material < -.5 or depth <= 0
        for sky_start in (0, 100):
            for height, slope in [(2, .025), (2200, 0), (10000, -.056)]:
                for distance in (80, 1800, 2508, 60000):
                    args = material, depth, geometry, sky_start, height, slope, distance
                    lines.append(f'Results[{len(expected)}] = probe{args};')
                    end = min(2508, distance) if sky else distance
                    start = min(sky_start if sky else 100, end)
                    # Independent midpoint reference, including rays from above and near the tangent.
                    step = (end - start) / 256
                    mass = step * sum(math.exp(-max(height+slope*(start+(i+.5)*step)-759.1, 0)/2000)
                                      for i in range(256))
                    expected.append((args, (math.exp(-3.912/50000*mass), end-start, distance,
                                             100000 if sky else min(geometry, 100000))))
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text('\n'.join(lines + ['}']), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2021', '-WX', '-O3',
                        '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)', asm)
    assert sorted(int(i) for i, _ in stores) == list(range(len(expected)))
    errors = []
    for index, values in stores:
        args, reference = expected[int(index)]
        bits = [int(v) & 0xffffffff for v in re.findall(r'i32 (\S+?)(?:,|$)', values)]
        actual = struct.unpack('4f', struct.pack('4I', *bits))
        if not all(math.isclose(a, b, rel_tol=1e-5, abs_tol=1e-6) for a, b in zip(actual, reference)):
            errors.append(f'{args}: {actual} != {reference}')
    assert not errors, f'{len(errors)} failures: ' + '\n'.join(errors[:4])
    print(f'PASS: {len(stores)} sky, horizon and real-geometry cloud fog cases')


if __name__ == '__main__':
    test_cloud_horizon_media()
