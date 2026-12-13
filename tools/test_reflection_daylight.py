"""DXC check of opaque DXR radiance, static probes and diffuse lighting at dusk.

Feed controlled texture returns into the actual surface composition. No tracing,
denoising, tone mapping, or GPU required. Set DXC or put dxc on PATH.
"""
import os
from pathlib import Path
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def fixture():
    source = (SHADERS / 'SurfaceLighting.hlsli').read_text(encoding='utf-8-sig')

    def section(start, end):
        first = source.index(start)
        return source[first:source.index(end, first)]

    surface = section('struct SurfaceData', 'float IsMaterialClass(')
    shading = section('static const uint kShadingStandard', 'float3 SurfaceTangent(')
    # Unroll the eight probe candidates so DXC can fold this fixture to constants.
    environment = section('float3 BlendLocalReflection(', 'float3 ApplySurfaceScreenEffectsWithAtmosphere(')
    return r"""
#define SHADER_RAYTRACING 1
#include "ThinFilm.hlsli"
static const float4 QualityFlags = 0, CloudTrace = 0, SceneRayFlags = 0;
static float4 SkyParameters, RaytracingFlags, Flags, HdrFlags;
static float4 ReflectionProbeCenters[8], ReflectionProbeSettings[8];
static const uint TextureSampler = 0;
struct TestTexture {
    float4 value;
    float4 SampleLevel(uint s, float2 uv, float lod) { return value; }
    void GetDimensions(uint mip, out uint w, out uint h, out uint count) { w = h = count = 1; }
};
static TestTexture RaytracedReflections, EnvironmentTexture, MegaLightTextures[1];
static TestTexture RaytracedVisibility, VisibilityBitmaskAO, DeinterleavedSSGI;
float3 VirtualMoonIrradiance() { return 0; }
float3 VirtualMoonDirection() { return 0; }
float3 CelestialAtmosphereTransmission(float y, float3 d) { return 1; }
float CloudSurfaceTransmittance(float3 p, float3 d) { return 1; }
float VirtualMoonSurfaceVisibility(float3 p, float3 n, float3 d) { return 1; }
float3 EvaluatePbrDirectLight(float3 n, float3 v, float3 l, float3 r, float3 a, float3 m, float s) { return 0; }
""" + surface + shading + environment.replace('[loop]', '[unroll]') + r"""
RWTexture2D<uint> Result;
[numthreads(1, 1, 1)] void Check() {
    float3 n = float3(0, 0, 1);
    float3 hit = float3(4, 2, 1), sky = float3(.01, .02, .04), probe = float3(2, 1, 4);
    SurfaceData mirror = BuildLightingSurface(1, n, float3(1, .04, .04), float4(0, 0, 0, 1));
    SurfaceData rough = mirror;
    rough.Roughness = .5;
    uint errors = 0;
    [unroll] for (uint i = 0; i < 4; ++i) {
        float daylight = i < 3 ? i * .5 : 0;
        SkyParameters = float4(i < 3, daylight, 1, 1);
        float scale = i == 0 ? .025 : (i == 1 ? .5125 : 1);
        RaytracingFlags.w = 1;
        RaytracedReflections.value = float4(hit, 3);
        ReflectionProbeCenters[0] = 0;
        errors += any(abs(EvaluateSurfaceEnvironment(mirror, n, 0, 0, 0, 0) - hit) > .00001);
        RaytracedReflections.value = float4(sky, 0);
        errors += any(abs(EvaluateSurfaceEnvironment(mirror, n, 0, 0, 0, 0) - sky) > .00001);
        ReflectionProbeCenters[0] = float4(0, 0, 0, 1);
        MegaLightTextures[0].value = float4(probe, 1);
        ReflectionProbeSettings[0] = float4(0, 1, 1, .425);
        RaytracedReflections.value = float4(hit, -3);
        errors += any(abs(EvaluateSurfaceEnvironment(rough, n, 0, 0, 0, 0) - .5 * (hit + scale * probe)) > .00001);
        RaytracingFlags.w = 0;
        errors += any(abs(EvaluateSurfaceEnvironment(rough, n, 0, 0, 0, 0) - scale * probe) > .00001);
        ReflectionProbeCenters[0] = 0;
        EnvironmentTexture.value = float4(probe, 1);
        errors += any(abs(EvaluateSurfaceEnvironment(rough, n, 0, 0, 0, 0) - scale * probe) > .00001);
        RaytracingFlags.w = 1;
        SurfaceData matte = BuildLightingSurface(1, n, float3(0, 1, 0), float4(0, 0, 0, .5));
        errors += any(abs(EvaluateSurfaceEnvironment(matte, n, 0, 0, 0, 0) - scale * probe / 3.14159265) > .00001);
        // Static sheen is added to the specular lobe, even when the DXR buffer is black.
        g_ShadingModel.Model = kShadingSheen;
        g_ShadingModel.Strength = 1;
        RaytracedReflections.value = 0;
        errors += any(abs(EvaluateSurfaceEnvironment(rough, n, 0, 0, 0, 0) - .1175 * scale * probe) > .00001);
        g_ShadingModel = (ShadingModelData)0;
        Flags.w = 1;
        HdrFlags.w = 2;
        DeinterleavedSSGI.value = float4(hit, 1);
        errors += any(abs(EvaluateSurfaceEnvironment(matte, n, 0, 0, 0, 0) - hit / 3.14159265) > .00001);
        Flags.w = HdrFlags.w = 0;
    }
    Result[uint2(0, 0)] = errors;
}
"""


def test_reflection_daylight():
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        probe, asm = folder / 'probe.hlsl', folder / 'probe.ll'
        probe.write_text(fixture(), encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-T', 'cs_6_5', '-E', 'Check', '-HV', '2021', '-O3',
                        '-I', SHADERS, '-Fo', folder / 'probe.dxil', '-Fc', asm, probe], check=True)
        store = next(line for line in asm.read_text(encoding='utf-8').splitlines()
                     if 'call void @dx.op.textureStore' in line)
        assert 'i32 undef, i32 0,' in store, f'Expected zero daylight errors, got: {store}'
    print('PASS: 32 DXR hit/miss, probe mix, static IBL, sheen, AO and GI daylight checks')


if __name__ == '__main__':
    test_reflection_daylight()
