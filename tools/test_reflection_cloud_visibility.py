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
    sky = section('SampleVisibleReflectionSky', 'SampleVisibleReflectionSkyWithClouds')
    query = ('RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | '
             'RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES>')
    assert sky.count(query) == 1
    return r"""
#include "CloudPanorama.hlsli"
static const float4 ReflectionCloudParallax = 0, ReflectionCamera = 0;
static const float2 SceneRayParameters = float2(100, .125);
static const uint SkyLutSampler = 0, LightingScene = 0, RAY_TELEMETRY_REFLECTION = 1;
static bool blocked;
static uint rays, samples, invalidFlags;
static float3 sky, sun;
static float4 cloud;
struct TestQuery {
    void TraceRayInline(uint scene, uint flags, uint mask, RayDesc ray) {
        ++rays;
        if (mask != 0x03 || flags != RAY_FLAG_NONE) ++invalidFlags;
    }
    bool Proceed() { return false; }
    uint CommittedStatus() { return blocked ? COMMITTED_TRIANGLE_HIT : COMMITTED_NOTHING; }
};
void CountTelemetryRay(uint kind) {}
struct TestPanorama {
    float4 SampleLevel(uint s, float2 uv, float lod) { ++samples; return cloud; }
};
static TestPanorama CloudPanoramaTexture;
float3 EvaluatePhysicalSkyFast(float3 direction, float footprint, bool discs) {
    return sky + (discs ? sun : 0);
}
""" + clouds + '\n' + sky.replace(query, 'TestQuery') + r"""
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Check() {
    float3 up = float3(0, 1, 0), horizon = float3(1, 0, 0);
    cloud = float4(4, 2, 1, .75);
    uint errors = 0;
    blocked = true;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true) != 0);
    errors += any(SampleVisibleReflectionSky(0, up, up, .01, false) != 0);
    errors += samples != 0;

    // Zero sky radiance is not evidence of occlusion.
    blocked = false;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true) != cloud.rgb);
    sky = float3(8, 4, 2);
    sun = float3(16, 8, 4);
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, horizon, .01, true) != float3(10, 5, 2.5));
    errors += any(SampleVisibleReflectionSky(0, up, up, .01, false) != sky);

    cloud = 0; // Null panorama, Sun only.
    sky = 0;
    errors += any(SampleVisibleReflectionSkyWithClouds(0, up, up, .01, true) != sun);
    errors += rays != 6 || samples != 3 || invalidFlags != 0;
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
    print('PASS: 6 reflected sky cases, one ray each, cloud sampling only on specular misses')


if __name__ == '__main__':
    test_reflection_cloud_visibility()
