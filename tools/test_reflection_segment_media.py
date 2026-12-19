"""DXC regression: fog must cover just the reflected segment, including sky misses.

Exercise the real primary hit/miss split, roughness cutoff, visibility and media
functions. Replace traversal and incident lighting with constants. Set DXC or
put dxc on PATH. No windows, driver or shader cache are needed.
"""
import math
import os
from pathlib import Path
import re
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def fixture():
    source = (SHADERS / 'RayReflectionsCS.hlsl').read_text(encoding='utf-8-sig')

    def section(first, last):
        start = source.index(first)
        end = source.index('\n}', source.index(last, start))
        return source[start:end + 2]

    clouds = section('float3 CloudPanoramaLookupDirection(', 'float3 AddReflectionClouds(')
    sky = section('float3 SampleVisibleReflectionSky(', 'float3 SampleVisibleReflectionSkyWithClouds(')
    sky, queries = re.subn(r'RayQuery<[^>]+>', 'TestQuery', sky)
    assert queries == 1
    policy = section('bool ReflectionSkyOnly(', 'bool ReflectionSkyOnly(')
    trace = source[source.index('void TraceReflectionPixel('):]
    cutoff = trace[trace.index('    if (ReflectionSkyOnly(roughness))'):trace.index('    float alpha =')]
    shading = trace[trace.index('        float3 sampleRadiance;'):
                    trace.index('        if (sampleHit && sampleDistance < hitDistance)')]
    helper = source[source.index('\n}', source.index('float3 ReflectionSunIrradiance(')) + 2:
                    source.index('#define MATERIAL_TEXTURE_HEAP_INCLUDED')]
    second = source.index('SampleVisibleReflectionSkyWithClouds(', source.index('skyFresnel *'))
    specular = source[second:source.index(' +\n', second)]
    return r"""
static float4 HeightFogParams0, HeightFogParams1, HeightFogParams2, HeightFogParams3, HeightFogParams4;
static float4 AtmosphereParams0, AtmosphereParams1, AtmosphereColor0, AtmosphereColor1;
static const float4 SkyParameters = float4(1,1,1,1), SkySunDirection = float4(0,1,0,0);
#include "AtmosphereLutCommon.hlsli"
static const float3 lamp = float3(1,2,4);
static float skyScale = 1, shaftScale;
float3 SafeNormalizeCommon(float3 v, float3 fallback) { return normalize(v); }
float3 AtmosphereSingleScatterFromDensityCommon(float rho, float3 d, float3 l, float3 sun) { return sun; }
float3 VirtualMoonDirection() { return float3(0,1,0); }
float3 VirtualMoonIrradiance() { return 0; }
float3 CelestialAtmosphereTransmission(float h, float3 d) { return 1; }
float CloudSunVisibility(float3 p) { return 1; }
float CloudShaftSunVisibility(float3 p) { return 1; }
float3 ReflectionSunIrradiance() { return lamp * shaftScale; }
float3 EvaluatePhysicalSkyFast(float3 d, float a, bool discs = true) { return skyScale * lamp; }
float3 EvaluatePhysicalSky(float3 d, float a) { return skyScale * lamp; }
// The atmospheric source excludes stars/discs; stand in for the real solar-scattering integrator.
static const float4 AtmosphereCamera = 0;
float2 SkySphereIntersection(float3 p,float3 d,float r) { return float2(-1,1); }
void MarchPhysicalSky(float3 d,float3 p,float3 sun,float dist,int v,int s,out float3 sky,out float3 t) {
    sky = skyScale * lamp; t = 1;
}
#include "ReflectionMedia.hlsli"
#include "CloudPanorama.hlsli"
#include "CameraProjection.hlsli"
static float4x4 ReflectionInvViewProjection = float4x4(1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,1,0);
static const float4 ReflectionCloudParallax = 0, ReflectionCamera = 0;
static const float2 SceneRayParameters = float2(100, .015);
static const uint4 ReSTIRState = uint4(0, 0, 0, 500);
static const uint SkyLutSampler = 0, LightingScene = 0, RAY_TELEMETRY_REFLECTION = 1;
static float4 ReflectionRadiance[1], NoisyRadiance[1], cloud;
static bool blocked, secondary;
struct TestQuery {
    void TraceRayInline(uint scene, uint flags, uint mask, RayDesc ray) {}
    bool Proceed() { return false; }
    uint CommittedStatus() { return blocked ? COMMITTED_TRIANGLE_HIT : COMMITTED_NOTHING; }
};
void CountTelemetryRay(uint kind) {}
struct TestPanorama {
    float4 SampleLevel(uint s, float2 uv, float lod) { return cloud; }
};
static TestPanorama CloudPanoramaTexture;
""" + clouds + '\n' + helper + '\n' + sky + '\n' + policy + r"""
static const float3 receiver = float3(3,0,4), axis = float3(1,0,0);
void Rough() {
    uint pixel = 0, storage = 0;
    float3 position = receiver, normal = axis, view = axis;
    float roughness = .75, parallaxDistance = 0;
""" + cutoff + r"""
}
float3 ShadeReflectionHit(uint a, uint b, float2 c, float3 position, float3 incoming, bool diffuseOnly,
                          uint seed, float travelledDistance = 0) {
    float3 normal = -axis;
    float roughness = .1;
    if (secondary)
        return """ + specular + r""";
    return lamp;
}
float3 Mirror(bool sampleHit, float sampleDistance) {
    RayDesc ray = (RayDesc)0;
    ray.Origin = receiver;
    float3 direction = axis;
    uint hitInstance = 0, hitPrimitive = 0, seed = 1, sampleIndex = 0;
    float2 hitBarycentrics = 0;
    float roughness = .1;
""" + shading + r"""
    return sampleRadiance;
}
bool matches(float3 value, float3 expected) {
    return all(abs(value - lamp * expected) < .00001);
}
RWTexture2D<uint> Result;
static uint slot;
void Expect(bool condition) {
    Result[uint2(slot++,0)] = uint(!condition);
}
[numthreads(1,1,1)] void Check() {
    // Camera -> receiver: 5; receiver -> object: 12. Homogeneous absorption:
    // height = .02/unit; air = density .6 x extinction .5 x distance scale .1.
    HeightFogParams0 = float4(0,.02,0,10);
    HeightFogParams2 = float4(1,20,0,0);
    HeightFogParams4 = float4(0,10,10,0);
    AtmosphereParams0 = float4(0,0,0,.6);
    AtmosphereParams1 = float4(0,.5,0,.1);
    Expect(matches(Mirror(true,12), 1));
    Expect(matches(Mirror(false,0), 1));
    HeightFogParams0.x = 1;
    Expect(matches(Mirror(true,12), exp(-.02 * 12)));
    AtmosphereParams0.x = 1;
    HeightFogParams0.x = 0;
    Expect(matches(Mirror(true,12), exp(-.03 * 5)));
    HeightFogParams0.x = 1;
    Expect(matches(Mirror(true,12) * exp(-.05 * 5), exp(-.02 * 17 - .03 * 10)));
    Expect(matches(Mirror(true,2), exp(-.05 * 2)));
    // Physical sky: the first 5 units have already been covered by the view.
    float expectedSky = exp(-.02 * 15 - .03 * 5);
    Expect(matches(Mirror(false,0), expectedSky));
    Rough();
    Expect(matches(ReflectionRadiance[0].rgb, expectedSky));
    // A second mirror hit has already used both the camera and first bounce.
    // Using eye-to-hit Euclidean distance would fail for this bent ray.
    secondary = true;
    Expect(matches(Mirror(true,12), expectedSky));
    Expect(matches(Mirror(true,2), expectedSky));
    secondary = false;
    cloud = float4(lamp * .75, 1);
    Expect(matches(Mirror(false,0), .75 * exp(-.05 * 5)));
    cloud = float4(lamp * .375, .5);
    Rough();
    Expect(matches(ReflectionRadiance[0].rgb, .375 * exp(-.05 * 5) + .5 * expectedSky));
    cloud = 0;
    HeightFogParams4.z = 0; // Froxels skip physical sky but not geometry.
    Expect(matches(Mirror(false,0), exp(-.02 * 15)));
    HeightFogParams4.y = 0;
    // Non-froxel raster air is additive only, with no ambient or extinction.
    AtmosphereColor1.a = 1;
    Expect(matches(Mirror(true,12), exp(-.02 * 12)));
    AtmosphereColor1.a = 0;
    Expect(matches(Mirror(false,0), exp(-.02 * 15)));
    Rough();
    Expect(matches(ReflectionRadiance[0].rgb, exp(-.02 * 15)));
    cloud = float4(lamp * .75, 1); // Already contains distant height fog.
    Expect(matches(Mirror(false,0), .75));
    blocked = true;
    Rough();
    Expect(all(ReflectionRadiance[0].rgb == 0));
    // No froxel: the additive shaft ends at 100 and never overlays physical sky.
    HeightFogParams0.x = 0;
    cloud = 0;
    blocked = false;
    AtmosphereColor0.a = .25;
    shaftScale = 1;
    Expect(matches(Mirror(true,120), 1 + .5 * (1 - exp(-.03 * 95))));
    Expect(matches(Mirror(false,0), 1));
    shaftScale = 0;
    AtmosphereColor0.a = 0;
    HeightFogParams0.x = 1;
    // Crossing the base plane must integrate the sub-base constant part
    // and the exponential tail. Reverse the ray and require reciprocity.
    AtmosphereParams1.x = .1;
    float wanted = COLUMN;
    Expect(abs(ReflectionAtmosphereColumn(-5,5,10) - wanted) < 1e-5);
    Expect(abs(ReflectionAtmosphereColumn(5,-5,10) - wanted) < 1e-5);
    // Constant lighting and no Sun: hemispherical ambient = (1 + .15) / 2.
    AtmosphereParams0.x = 0;
    HeightFogParams1 = float4(1,1,1,0);
    HeightFogParams2.w = 1;
    Expect(matches(Mirror(true,12), .575 + .425 * exp(-.02 * 12)));
    HeightFogParams1 = 0;
    HeightFogParams2.xy = float2(100,100);
    HeightFogParams3 = float4(1,0,0,0); // Freeze noise coordinates to a uniform sample.
    Expect(matches(Mirror(true,12), exp(-.02 * 12 * HeightFogDensityVariation(receiver))));
    HeightFogParams3 = 0;
    HeightFogParams2.xy = float2(1,20);
    // Off-axis orthographic pixel has view distance 4, not length(receiver)=5.
    ReflectionInvViewProjection = float4x4(4,0,0,0, 0,4,0,0, 0,0,-8,0, 0,0,8,1);
    AtmosphereParams0.x = 1;
    AtmosphereParams1.x = 0;
    HeightFogParams4 = float4(0,10,10,0);
    Expect(matches(Mirror(true,12), exp(-.02 * 12 - .03 * 6)));
    Rough();
    Expect(matches(ReflectionRadiance[0].rgb, exp(-.02 * 16 - .03 * 6)));
    HeightFogParams4.yz = float2(3,3);
    HeightFogParams2.y = 3;
    Expect(matches(Mirror(false,0), 1));
    Expect(matches(Mirror(true,12), exp(-.02 * 12)));
    Expect(matches(Mirror(true,0), 1));
    // Sky froxels render to FogDepth.y, even beyond a shorter analytical limit.
    HeightFogParams4.yz = float2(10,10);
    Expect(matches(Mirror(false,0), exp(-.05 * 6)));
    // Aerial perspective belongs to the extra geometry segment only. The
    // physical sky already contains its view-path scattering.
    AtmosphereParams0 = float4(1,.42,.075,.36);
    HeightFogParams0.x = 0;
    HeightFogParams2.z = 1;
    HeightFogParams4 = 0;
    skyScale = .5;
    // Real RGB extinction: retain the first-order signal on both sides of the old T > .999 cut.
    const float3 rayleigh = float3(5.8,13.5,33.1) * 1e-6;
    const float mie = 21e-6 * 1.11;
    const float3 ozone = float3(.65,1.881,.085) * 1e-6;
    Expect(matches(Mirror(true,0), 1));
    Expect(matches(Mirror(true,1), .5 + .5 * exp(-(rayleigh + mie))));
    Expect(matches(Mirror(true,17), .5 + .5 * exp(-(rayleigh + mie) * 17)));
    float3 thinSky = ApplyReflectionAerialPerspective(0, axis, 0.0001, 0);
    Expect(all(abs(thinSky / (lamp * .5 * (rayleigh + mie) * .0001) - 1) < .00001));
    AtmosphereParams0.w = 0;
    Expect(all(ApplyReflectionAerialPerspective(0,axis,1000,lamp) == lamp));
    AtmosphereParams0.w = .36;
    Expect(matches(Mirror(true,18), .5 + .5 * exp(-(rayleigh + mie) * 18)));
    Expect(matches(Mirror(true,1000), .5 + .5 * exp(-(rayleigh + mie) * 1000)));
    float3 hill = rayleigh * exp(-1200./8000.) + mie * exp(-1.);
    float3 high = rayleigh * exp(-25000./8000.) + mie * exp(-25000./1200.) + ozone;
    Expect(matches(ApplyReflectionAerialPerspective(float3(0,1200,0),axis,1000,lamp), .5 + .5 * exp(-hill * 1000)));
    Expect(matches(ApplyReflectionAerialPerspective(float3(0,25000,0),axis,1000,lamp), .5 + .5 * exp(-high * 1000)));
    Expect(matches(Mirror(false,0), .5));
    Rough();
    Expect(matches(ReflectionRadiance[0].rgb, .5));
}
""".replace('COLUMN', str(.6 * (5 + 10 * (1 - math.exp(-.5)))))


def test_reflection_segment_media():
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        probe, asm = folder / 'probe.hlsl', folder / 'probe.ll'
        shader = fixture()
        probe.write_text(shader, encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'Check', '-HV', '2021', '-O3',
                        '-I', SHADERS, '-Fo', folder / 'probe.dxil', '-Fc', asm, probe], check=True)
        cases = [line.strip() for line in shader.splitlines() if line.startswith('    Expect(')]
        stores = re.findall(r'call void @dx\.op\.textureStore\.i32\(i32 67, [^,]+, i32 (\d+), i32 0, '
                            r'i32 undef, i32 (\d+),', asm.read_text(encoding='utf-8'))
        assert cases and sorted(int(i) for i, _ in stores) == list(range(len(cases))), 'Incomplete constant folding'
        failed = [cases[int(i)] for i, error in stores if int(error)]
        assert not failed, f'{len(failed)} failed fog checks:\n' + '\n'.join(failed)
    print(f'PASS: {len(cases)} reflected segment, secondary, sky, cloud, orthographic and aerial checks')


if __name__ == '__main__':
    test_reflection_segment_media()
