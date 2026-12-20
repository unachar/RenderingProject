"""DXC-fold the production cloud-gap integrator with controlled sun columns. No GPU needed."""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

SHADERS = Path(__file__).resolve().parents[1] / 'shader/hlsl'

PROBE = """
static uint mode, calls;
static bool reverse;
static const uint4 CloudQuality = uint4(64, 8, 0, 1);
static const float4 CloudLayer = float4(1, 2, 1, 1), CloudShape = 1, CloudExtent = 1;
static const float4 CloudSunSampling = float4(128, 24, 16, 0), CloudSunLight = 1;
static const float4 CloudSunGrid = float4(0, 0, 1, 2), CloudLighting = 0;
static const float4 SkySunDirection = float4(0, 1, 0, 1), CloudTrace = 1;
static const float4 AtmosphereColor0 = 1, AtmosphereParams0 = 1;
static const float4 AtmosphereParams1 = float4(0, 0, 0, 1), HeightFogParams4 = 0;
static const float4 LightColors[1] = {float4(1,1,1,1)};
static const float CloudSolarRadius = 0.00465;
static float4 CloudTemporal;
static const float4 HeightFogParams0 = float4(0,0,1,1);
static uint4 FroxelExtent;
float SliceToDistance(float slice) { return slice; }
float HeightFogOpticalDepth(float h0, float h1, float distance) { return 0; }
int CloudSunIndex() { return 0; }
float3 SafeNormalizeCommon(float3 p, float3 fallback) { return p; }
float2 CloudHeightBounds() { return CloudLayer.xy; }
float CloudSunDepthScale() { return 1; }
float AtmosphereDensityCommon(float3 p) { return 1; }
float3 AtmosphereSingleScatterFromDensityCommon(float v, float3 dir, float3 sun, float3 light) { return 1; }
bool CloudSunGridMatches(float3 sun) { return mode >= 3; }
float CloudShaftFeatureWidth() { return 1; }
float3 CloudSunGridCoord(float3 p) { return float3((64.5+0.1)/128, (64.5+0.1)/128, 1); }
float CloudSunGridWeight(float2 uv) { return mode == 3 ? 0 : 1; }
float CloudReadSunDepth(float3 p) { return 2.56; }
void dimensions(out uint w, out uint h, out uint d) { w = h = 128; d = 25; }
// One opaque column contributes 1% of the bilinear footprint.
float depthAt(float3 p, float level) { return p.x > .51 && p.y > .51 ? 256 : 0; }
float CloudMarchOpticalDepth(float3 p, float3 sun, float dist, float angle)
{
    ++calls;
    return mode == 1 || (mode == 2 && ((p.y >= .5) != reverse)) ? 32 : 0;
}
"""
MAIN = """
RWStructuredBuffer<uint2> Results : register(u0);
uint2 gap(uint test)
{
    mode = test == 14 ? 0 : (test == 15 ? 1 : (test >= 6 ? 2 : test));
    reverse = test == 13;
    FroxelExtent = uint4(1, 1, test >= 18 ? 16 : 4, 0);
    calls = 0;
    CloudTemporal = test == 5 || test == 25 ? 0 : 1;
    float3 ray = float3(0,1,0);
    float v;
    if (test == 6)
        v = HeightFogCloudVisibility(0, ray, 1, ray, 1);
    else if (test == 7)
        v = FroxelCloudVisibility(0, ray * .27, ray, .27, ray, .27, 0);
    else if (test == 8)
    {
        // First in-cloud sample of a long path: do not waste all anchors above the cloud.
        CloudShaftPath path = PrepareCloudShaftPath(0, ray * 20, ray, 16);
        v = CloudShaftTraceVisibility(path, ray * .1, .005);
    }
    else if (test >= 21)
    {
        // The higher orders of height fog survive a blocked geometry ray; gas does not.
        bool2 q = FroxelSunShadowQueries(test != 24, test != 23, true, test == 22 || test == 25 ? 1 : 0);
        v = (q.x ? 1 : 0) + (q.y ? 2 : 0);
    }
    else if (test >= 12)
    {
        // Four strata: split the lit/dark half of a thick slice in either order.
        // One stratum: weighted jitter should prefer the near half with probability .8808.
        float tau = test == 16 || test == 20 ? 1e-6 : (test == 17 ? 32 : 4);
        float jitter = test == 19 ? .95 : (test >= 18 ? .8 : .27);
        v = FroxelCloudVisibility(0, ray * jitter, ray, jitter, ray, jitter, tau);
    }
    else if (test >= 9)
    {
        // Above the cloud top, disabled shadows are neutral; an enabled sun below the horizon is occluded.
        CloudTemporal = test == 10 ? 0 : 1;
        CloudShaftPath path = PrepareCloudShaftPath(ray * 4, ray * 4, test == 11 ? ray : -ray, 16);
        v = CloudShaftTraceVisibility(path, ray * 4, .5);
    }
    else
        v = CloudGapScattering(0, ray, 1, 1, 0).x;
    return uint2(asuint(v), calls);
}
[numthreads(1,1,1)] void main() {
"""


def test_cloud_shaft_support():
    medium = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    def function(file, signature):
        src = (SHADERS / file).read_text(encoding='utf-8-sig')
        start = src.index(signature)
        return src[start:src.index('\n}', start) + 2]

    gap = function('CloudCompositePS.hlsl', 'float3 CloudGapScattering(')
    fog = '#include "HeightFogShadowSampling.hlsli"\n' + function('HeightFogSky.hlsli', 'float HeightFogCloudTap(') + '\n' + function('HeightFogSky.hlsli', 'float HeightFogCloudVisibility(')
    froxel = function('AdvancedEffectsCS.hlsl', 'float FroxelCloudVisibility(')
    queries = function('AdvancedEffectsCS.hlsl', 'bool2 FroxelSunShadowQueries(')
    a = medium.index('float CloudShaftColumnVisibility(')
    b = medium.index('float CloudShaftFeatureWidth(', a)
    c = medium.index('float CloudShaftGridConfidence(', b)
    helpers = medium[a:b] + medium[c:medium.index('\n#endif', c)]
    helpers = helpers.replace('CloudSunVolume.GetDimensions', 'dimensions')
    helpers = helpers.replace('CloudSunVolume.SampleLevel(CloudWrap, ', 'depthAt(')
    # No grid: clear, opaque, half lit. Grid edge: clear. Grid interior: 1% opaque. Disabled.
    # Fog: 6 of 8 quadratic intervals are lit. Froxel: 2 of 4 jittered samples are lit.
    expected = (1, 0, .5, 1, .99, 0, (6/8)**2, .5, 1, 0, 1, 1)
    # Integral over the near half divided by the whole slice: 1 / (1 + exp(-tau / 2)).
    near = 1 / (1 + math.exp(-2))
    expected += (near, 1 - near, 1, 0, .5, 1 / (1 + math.exp(-16)), 1, 0, 0, 1, 3, 0, 0, 2)
    budgets = (8, 8, 8, 8, 0, 0, 8, 4, 2, 0, 0, 0, 4, 4, 4, 4, 4, 4, 1, 1, 1, 0, 0, 0, 0, 0)
    lines = [PROBE, helpers.replace('[loop]', '[unroll(2)]'), gap, fog, froxel, queries, MAIN]
    for i in range(len(expected)):
        lines.append(f'Results[{i}] = gap({i});')
    source = '\n'.join(lines + ['}']).replace('[loop]', '[unroll]')
    with tempfile.TemporaryDirectory() as folder:
        tmp = Path(folder)
        shader = tmp / 'probe.hlsl'
        shader.write_text(source, encoding='utf-8')
        subprocess.run([os.environ.get('DXC', 'dxc'), '-E', 'main', '-T', 'cs_6_0', '-HV', '2018',
                        '-WX', '-O3', '-I', str(SHADERS), '-Fo', tmp / 'probe.dxil', '-Fc', tmp / 'probe.ll', shader], check=True)
        asm = (tmp / 'probe.ll').read_text(encoding='utf-8')
    stores = re.findall(r'@dx.op.bufferStore.i32\(.*?i32 (\d+), i32 0, i32 (\d+), i32 (\d+),', asm)
    assert sorted(int(i) for i, _, _ in stores) == list(range(len(expected)))
    for index, bits, calls in stores:
        i = int(index)
        result, = struct.unpack('f', struct.pack('I', int(bits)))
        assert math.isclose(result, expected[i], abs_tol=5e-6), (i, result, expected[i])
        assert int(calls) == budgets[i], (i, calls)
    print(f'PASS: {len(expected)} shaft transport probes (Beer weighting, cloud/geometry shadows, trace budgets)')


if __name__ == '__main__':
    test_cloud_shaft_support()
