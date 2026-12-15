"""DXC-only regression for cloud visibility in rough and secondary specular reflections.

Set DXC or put dxc on PATH. Simulate traversal results, not sky visibility decisions.
"""
import os
from pathlib import Path
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def fixture():
    source = (SHADERS / 'RayReflectionsCS.hlsl').read_text(encoding='utf-8-sig')

    def section(first, last):
        start = source.index('float3 ' + first + '(')
        end = source.index('\n}', source.index('float3 ' + last + '(', start))
        return source[start:end + 2]

    clouds = section('CloudPanoramaLookupDirection', 'AddReflectionClouds')
    media = source[source.index('float ReflectionCameraDistance('):
                   source.index('#define MATERIAL_TEXTURE_HEAP_INCLUDED')]
    sky = section('SampleVisibleReflectionSky', 'SampleVisibleReflectionSkyWithClouds')
    query = ('RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | '
             'RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>')
    assert sky.count(query) == 1

    # Feed a known GBuffer sample through the real primary reflection setup
    # and roughness cutoff branch. Leave adaptive replay and random sampling out.
    start = source.index('bool ReflectionSkyOnly(')
    policy = source[start:source.index('\n}', start) + 2]
    trace = source[source.index('void TraceReflectionPixel('):]
    setup = trace[trace.index('    const float4 normalSample ='):trace.index('    float4 adaptiveSignal;')]
    setup = setup.replace('ReflectionNormal.Load(int3(pixel, 0))', 'float4(.5, .5, 0, normalAlpha)')
    setup = setup.replace('ReflectionMaterial.Load(int3(pixel, 0)).y', 'materialRoughness')
    cutoff = trace[trace.index('    if (ReflectionSkyOnly(roughness))'):trace.index('    float alpha =')]
    return r"""
#include "CloudPanorama.hlsli"
#include "CameraProjection.hlsli"
static const float4 ReflectionCloudParallax = 0, ReflectionCamera = 0;
static const float2 SceneRayParameters = float2(100, .015);
static float4x4 ReflectionInvViewProjection = float4x4(1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,1,0);
static const uint4 ReSTIRState = uint4(0, 0, 0, 500);
static float4 ReflectionRadiance[1], NoisyRadiance[1];
static float3 lastOrigin;
static const uint SkyLutSampler = 0, LightingScene = 0, RAY_TELEMETRY_REFLECTION = 1;
static bool blocked;
static uint rays, samples, invalidFlags;
static float3 sky, sun;
static float4 cloud;
struct TestQuery {
    bool hit;
    void TraceRayInline(uint scene, uint flags, uint mask, RayDesc ray) {
        ++rays;
        lastOrigin = ray.Origin;
        // Receiver mesh at z=4. Its POM-displaced depth is NOT in the TLAS.
        hit = blocked;
        if (ray.Direction.z < 0) {
            float t = (4 - ray.Origin.z) / ray.Direction.z;
            hit = hit || (t >= ray.TMin && t <= ray.TMax);
        }
        if (mask != 0x03 || flags != RAY_FLAG_NONE) ++invalidFlags;
    }
    bool Proceed() { return false; }
    uint CommittedStatus() { return hit ? COMMITTED_TRIANGLE_HIT : COMMITTED_NOTHING; }
};
void CountTelemetryRay(uint kind) {}
struct TestPanorama {
    float4 SampleLevel(uint s, float2 uv, float lod) { ++samples; return cloud; }
};
static TestPanorama CloudPanoramaTexture;
float3 EvaluatePhysicalSkyFast(float3 direction, float footprint, bool discs) {
    return sky + (discs ? sun : 0);
}
// Isolate traversal and panorama composition here. The enabled media
// integration is covered by test_reflection_segment_media.py.
static const float4 HeightFogParams4 = 0;
float3 ReflectionSunIrradiance() { return 0; }
float ReflectionSkyFogDistance(float d) { return 0; }
float ReflectionHeightFogTransmittance(float3 o, float3 v, float d, float c) { return 1; }
float3 ReflectionHeightFogSource(float3 o, float3 v, float d, float3 s) { return 0; }
float3 ApplyReflectionSkyAtmosphere(float3 o, float3 v, float c, float3 s, float3 l) { return l; }
""" + clouds + '\n' + media + '\n' + sky.replace(query, 'TestQuery') + '\n' + policy + r"""
void Receiver(float3 position, float normalAlpha, float materialRoughness) {
    uint pixel = 0, storage = 0;
""" + setup + cutoff + r"""
}
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Check() {
    float3 up = float3(0, 1, 0), horizon = float3(1, 0, 0);
    cloud = float4(4, 2, 1, .75);
    uint errors = 0;
    blocked = true;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true, 0) != 0);
    errors += any(SampleVisibleReflectionSky(0, up, up, .01, false) != 0);
    errors += samples != 0;

    // Zero sky radiance is not evidence of occlusion.
    blocked = false;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true, 0) != cloud.rgb);
    sky = float3(8, 4, 2);
    sun = float3(16, 8, 4);
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, horizon, .01, true, 0) != float3(10, 5, 2.5));
    errors += any(SampleVisibleReflectionSky(0, up, up, .01, false) != sky);

    cloud = 0; // Null panorama, Sun only.
    sky = 0;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true, 0) != sun);
    errors += rays != 6 || samples != 3 || invalidFlags != 0;

    // Oblique camera: (.03, 0, .04) displacement along a unit (.6, 0, .8) ray.
    // The receiver must not hide its own sky, but a separate occluder still must.
    float3 mesh = float3(3, 0, 4), displaced = mesh + float3(.03, 0, .04);
    Receiver(displaced, -.05, .5);
    errors += rays != 6; // exact cutoff: full trace, outside this probe
    Receiver(displaced, -.05, .5009765625);
    errors += any(ReflectionRadiance[0] != float4(sun, 0));
    errors += any(NoisyRadiance[0] != float4(sun, 65504));
    errors += any(abs(lastOrigin - float3(3, 0, 3.985)) > 1e-5);
    blocked = true;
    Receiver(displaced, -.05, 1);
    errors += any(ReflectionRadiance[0] != 0);
    blocked = false;
    Receiver(mesh, 0, .75);
    errors += any(ReflectionRadiance[0] != float4(sun, 0));
    Receiver(mesh, 1, .75);
    errors += any(abs(lastOrigin - float3(3, 0, 3.985)) > 1e-5);

    // Orthographic: an off-center pixel still moves only along the camera axis.
    ReflectionInvViewProjection = float4x4(4,0,0,0, 0,4,0,0, 0,0,-8,0, 0,0,8,1);
    Receiver(mesh + float3(0, 0, .05), -.05, .75);
    errors += any(ReflectionRadiance[0] != float4(sun, 0));
    errors += any(abs(lastOrigin - float3(3, 0, 3.985)) > 1e-5);
    errors += rays != 11 || samples != 7 || invalidFlags != 0;
    Result[uint2(0, 0)] = errors;
}
"""


def test_reflection_cloud_visibility():
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        probe = folder / 'probe.hlsl'
        probe.write_text(fixture(), encoding='utf-8')
        asm = folder / 'probe.ll'
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'Check', '-HV', '2021', '-O3',
                        '-I', SHADERS, '-Fo', folder / 'probe.dxil', '-Fc', asm, probe], check=True)
        code = asm.read_text(encoding='utf-8')
        store = next(row for row in code.splitlines() if 'call void @dx.op.textureStore' in row)
        assert 'i32 undef, i32 0,' in store, f'Expected zero visibility errors, got: {store}'
    print('PASS: 6 reflected sky cases and 6 primary receiver cases, including POM self-occlusion')


if __name__ == '__main__':
    test_reflection_cloud_visibility()
