"""DXC probe for the reflected sun on transparent water, plus DXR cloud table layout."""
from pathlib import Path
import math
import re
import tempfile

from test_reflection_sunlight import HLSL, ROOT, compile_shader


def test_glass_hit_transmission():
    glass = (HLSL / 'GeometryGlass.hlsli').read_text(encoding='utf-8-sig')
    lights = (HLSL / 'GlassHitLighting.hlsli').read_text(encoding='utf-8-sig')
    # Only the reflected hit opts in. The refracted path and other lights stay unchanged.
    reflected = glass[glass.index('float3 TraceTransparentRadiance('):glass.index('float3 TraceTransparentReflection(')]
    assert 'GlassHitRadiance(hit, direction, true)' in reflected
    assert 'GlassHitRadiance(hit, direction)' in glass[glass.index('bool IntegrateGeometryGlass('):]
    assert 'reflectedHit ? CloudSunIndex() : -1' in lights and '(int)i == reflectedSunIndex' in lights
    # Exercise the production visibility/attenuation code. Fix the BRDF, shadow
    # and cloud inputs; keep the actual height-fog column and light transport.
    light = lights[lights.index('float3 GlassEvaluateWorldLight('):lights.index('float3 GlassEvaluateWorldDirect(')]
    probe_source = r"""
static float4 HeightFogParams0, HeightFogParams1, HeightFogParams2, HeightFogParams3, HeightFogParams4;
#include "HeightFog.hlsli"
static const float4 SceneRayFlags = float4(1,0,1,0);
static float cloud;
float CloudSunVisibility(float3 p) { return cloud; }
float3 SafeNormalizeCommon(float3 a, float3 b) { return b; }
void ResolveSingleLightCommon(float3 p, float4 d, float4 pos, float4 e, out float3 l, out float a, out float v) {
    l = d.xyz; a = 1; v = 0;
}
struct PbrSurfacePrecomputed { float3 F0; };
struct ShadingModelData { uint model; };
float3 EvaluateRectLightLtcTinted(float3 a,float3 b,float3 c,float3 d,float3 e,float f,float g,
                                  float3 h,float3 i,float3 j,float k,float3 m) { return 0; }
float3 EvaluatePbrLobes(float3 n,float3 v,float3 l,PbrSurfacePrecomputed p,ShadingModelData m) { return 1; }
float3 TraceSceneDirectionalShadowColor(float3 p,float3 n,float3 l) { return .5; }
float3 TraceSceneLocalShadowColor(float3 p,float3 n,float3 l,float3 x,float r) { return 1; }
""" + light + r"""
float Sun(bool reflected) {
    float3 up = float3(0,1,0);
    return GlassEvaluateWorldLight(0, up, up, 1, 0, .5, .04, 1, float4(up,0), 0, 0, 1, true,
                                   (PbrSurfacePrecomputed)0, 0, reflected).r;
}
RWTexture2D<uint> Result;
[numthreads(1,1,1)] void Check() {
    HeightFogParams0 = float4(1, .015, 0, 80);
    cloud = .25;
    uint errors = abs(Sun(true) - .5 * .25 * FOG_T) > 1e-6;
    errors += uint(Sun(false) != .5);
    cloud = 1;
    errors += uint(abs(Sun(true) - .5 * FOG_T) > 1e-6);
    HeightFogParams0.x = 0;
    errors += uint(Sun(true) != .5);
    cloud = .25;
    errors += uint(Sun(true) != .125);
    errors += uint(Sun(false) != .5);
    Result[uint2(0,0)] = errors;
}
""".replace('FOG_T', str(math.exp(-.015 * 80 * (1 - math.exp(-20)))))
    with tempfile.TemporaryDirectory() as temp:
        folder = Path(temp)
        probe = folder / 'glass_sun.hlsl'
        probe.write_text(probe_source, encoding='utf-8')
        assembly = compile_shader(folder, probe, 'Check')
        store = next(row for row in assembly.splitlines() if 'call void @dx.op.textureStore' in row)
        assert 'i32 undef, i32 0,' in store, f'Expected zero glass visibility errors: {store}'


def test_sun_volume_binding():
    # D3D12 descriptors append in table order. A valid t37 shader alone will
    # not catch an engine that still points the SRV at the first vertex buffer.
    source = (ROOT / 'source/rendering/rayreflections.cpp').read_text(encoding='utf-8-sig')
    ranges = re.findall(r'ranges\[(\d+)\]\.Init\(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, (\d+), (\d+)(?:, (\d+))?\);', source)
    table = {int(i): (int(count), int(reg), int(space or 0)) for i, count, reg, space in ranges}
    root = re.search(r'parameters\[kCloudPanoramaRootParameter\]\.InitAsDescriptorTable\((\d+), &ranges\[(\d+)\]\)', source)
    count, start = map(int, root.groups())
    assert [table[i] for i in range(start, start + count)] == [(1,2,6), (2,31,0), (1,37,0)]
    assert 'kCloudSunDescriptor = kCloudNoiseDescriptors + 2;' in source
    assert 'kVertexDescriptors = kCloudSunDescriptor + 1;' in source
    assert re.search(r'CreateShaderResourceView\(CloudRenderer::GetSunOpticalDepth\(\),.*?\s+Cpu\(frame\.Heap.Get\(\), kCloudSunDescriptor\)', source)


if __name__ == '__main__':
    test_glass_hit_transmission()
    test_sun_volume_binding()
    print('PASS: 6 transparent sun controls and reflected sky/noise/sun descriptor layout')
