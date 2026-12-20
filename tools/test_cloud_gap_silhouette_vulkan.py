"""Run the real cloud-gap integration and off-grid shadow path against an independent radiance integral.

Linux / CPU Vulkan ICD, Vulkan headers, C++17 and DXC are required. From the repository root:
    DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include python3 tools/test_cloud_gap_silhouette_vulkan.py

The optical-depth lookup is replaced by a known slanted attenuation edge. This tests view integration,
receiver clipping, cache-anchor interpolation and opacity compositing, not noise generation or GPU timings.
"""
import array
import math
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
W, H, CASES = 96, 64, 36

SETUP = r"""
static uint mode, traceCalls;
static const uint4 CloudQuality = uint4(64, 8, 0, 1);
static const float4 CloudSunLight = 1, CloudSunGrid = 1;
static float4 CloudSunSampling;
static const float4 CloudExtent = float4(96, 64, 48, 32), CloudTrace = float4(100,0,1,1);
static const float4 SkySunDirection = float4(0,1,0,1), CloudShape = 1;
static const float4 AtmosphereColor0 = 1, AtmosphereParams0 = 1;
static const float4 LightColors[1] = {float4(1,1,1,1)};
static float4 CloudTemporal, CloudLighting, HeightFogParams4, AtmosphereParams1;
static const float CloudSolarRadius = 0.00465;
float3 SafeNormalizeCommon(float3 v, float3 fallback) { return normalize(v); }
int CloudSunIndex() { return 0; }
float CloudSunDepthScale() { return 1; }
float2 CloudHeightBounds() { return float2(3, 5); }
bool CloudSunGridMatches(float3 sun) { return false; }
float CloudShaftFeatureWidth() { return 1; }
float3 CloudSunGridCoord(float3 p) { return 0; }
float CloudShaftGridConfidence(float2 uv, float s) { return 0; }
float CloudShaftColumnVisibility(float3 uv, float s, inout float w) { return 1; }
float AtmosphereDensityCommon(float3 pos) { return 1; }
float3 AtmosphereSingleScatterFromDensityCommon(float m, float3 dir, float3 sun, float3 light) { return 1; }
float CloudMarchOpticalDepth(float3 p, float3 sun, float d, float penumbra)
{
    ++traceCalls;
    if (mode == 1) return 40;
    if (mode == 0 || mode == 3) return 0;
    float orient = mode >= 18 ? -1 : 1;
    float edge = .5 + (p.x - orient * 0.42*p.z + 0.11*p.y) * .8;
    float t = saturate(edge);
    if (mode >= 27) t -= saturate(edge-1.25);
    return -log(max(t, 1e-8));
}
"""
MAIN = r"""
RWStructuredBuffer<float> Result : register(u0);
[numthreads(64,1,1)] void main(uint3 id : SV_DispatchThreadID)
{
    const uint n = 96*64;
    if(id.x >= 36*n) return;
    mode = id.x/n;
    traceCalls=0;
    CloudSunSampling=float4(128,24,mode>=9 ? 2*(12+((mode-9)%9)) : 40,0);
    uint2 pixel = uint2(id.x % 96, (id.x/96) % 64);
    float2 uv = (pixel + .5) / float2(96,64);
    float3 eye = float3((uv.x-.5)*8 + (mode == 8 || mode >= 18 ? .125 : 0),0,-2);
    float3 ray = normalize(float3((uv.x-.5)*.5, .4+.5*uv.y, 1));
    float receiver = mode == 3 ? .5 : (pixel.x % 9 == 0 ? .75 : 6+6*uv.y);
    CloudTemporal = float4(0,1,0,mode == 4 ? 0 : 1);
    CloudLighting = float4(0,0,0,mode == 6 || mode >= 9 ? 1 : 0);
    HeightFogParams4 = float4(0,mode == 3 || mode == 7 ? 1 : 0,0,0);
    AtmosphereParams1 = float4(0,.065,0,1);
    float opacity = mode == 5 ? 0 : ((pixel.y % 3 == 0) ? .25 : 1.0);
    Result[id.x] = CloudGapScattering(eye,ray,receiver,opacity,uv).r;
    Result[36*n+id.x] = float(traceCalls);
}
"""
RUNNER = r"""
#include "harness.inc"
int main() {
    try {
        constexpr unsigned n=96*64*36;
        Harness h; h.Init();
        Buffer out; h.Alloc(out,2*n*sizeof(float)); h.Bind(4,out);
        auto p=h.Compile("gap.spv","main");
        h.Dispatch({{p,(n+63)/64}});
        std::ofstream raw("pixels.bin", std::ios::binary);
        raw.write(reinterpret_cast<const char*>(out.data), 2*n*sizeof(float));
        Require(raw.good(),"pixel write");
    } catch (std::exception const& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
"""


def shader_source():
    # Production functions are extracted unchanged. Only environment inputs are controlled.
    gap = (SHADERS / 'CloudCompositePS.hlsl').read_text(encoding='utf-8-sig')
    medium = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    s = medium.index('struct CloudShaftPath')
    e = medium.index('#endif', medium.index('float CloudShaftTraceVisibility(', s))
    i = gap.index('float3 CloudGapScattering(')
    j = gap.index('\n}', i) + 2
    return '\n'.join((SETUP, medium[s:e], gap[i:j], MAIN))


def expected(x, y, mode):
    # Integrate exp(-sigma * (s-start)) * saturate(a+b*s) in closed form on each linear segment.
    u, v = (x+.5)/W, (y+.5)/H
    if mode in (4, 5):
        return 0.
    rx, ry, rz = (u-.5)*.5, .4+.5*v, 1.
    length = math.sqrt(rx*rx+ry*ry+rz*rz)
    rx, ry, rz = rx/length, ry/length, rz/length
    start = float(mode in (3, 7))
    receiver = .5 if mode == 3 else (.75 if x % 9 == 0 else 6+6*v)
    end = min(receiver, 3./ry)
    if end <= start:
        return 0.
    k = .065
    orient = -1 if mode >= 18 else 1
    a = .5 + .8*((u-.5)*8 + (.125 if mode == 8 or mode >= 18 else 0) + orient*.84)
    b = .8*(rx-orient*.42*rz+.11*ry)
    points = (0.,1.,1.25,2.25) if mode >= 27 else (0.,1.)
    cuts = [start,end]+([s for point in points if start < (s:=(point-a)/b) < end] if b else [])
    cuts.sort()
    integral = 0.
    for lo, hi in zip(cuts,cuts[1:]):
        mid = a+b*(lo+hi)*.5
        slope = b if 0 < mid < 1 else 0.
        c = min(1., max(0., a+b*lo))
        if mode >= 27:
            slope -= b if 1.25 < mid < 2.25 else 0.
            c -= min(1.,max(0.,a+b*lo-1.25))
        if mode in (0,3):
            c, slope = 1., 0.
        elif mode == 1:
            c, slope = math.exp(-40), 0.
        dt = hi-lo
        area = -math.expm1(-k*dt)/k
        first_moment = (area - dt*math.exp(-k*dt))/k
        integral += math.exp(-k*(lo-start))*(c*area+slope*first_moment)
    return integral*(.25 if y%3 == 0 else 1.)


def test_cloud_gap_silhouette_vulkan():
    compiler = shutil.which(os.environ.get('DXC', 'dxc'))
    if not compiler:
        raise RuntimeError('Set DXC to the path of a SPIR-V capable dxc')
    shared = (ROOT / 'tools/test_unified_field_software_vulkan.cpp').read_text()
    with tempfile.TemporaryDirectory(prefix='shaft-silhouette-') as tmp:
        work = Path(tmp)
        def run(args):
            subprocess.run(args, cwd=work, env={**os.environ, 'XDG_CACHE_HOME':str(work/'cache')}, check=True)
        (work/'gap.hlsl').write_text(shader_source(),encoding='utf-8')
        (work/'harness.inc').write_text(shared[:shared.index('int main() {')])
        (work/'run.cpp').write_text(RUNNER)
        run([compiler, '-spirv', '-fspv-target-env=vulkan1.2', '-fvk-use-dx-layout', '-T', 'cs_6_0',
             '-E','main','-WX','-O3','-fvk-bind-register','u0','0','4','0','gap.hlsl','-Fo','gap.spv'])
        run([os.environ.get('CXX','c++'),'-std=c++17','-O2','-Werror','-Wall','-Wextra','-pedantic',
             '-I',os.environ.get('VULKAN_INCLUDE','/usr/include'),'-I',str(ROOT/'source'),'run.cpp',
             '-l:libvulkan.so.1','-o','run'])
        run([str(work/'run')])
        vals = array.array('f')
        with (work/'pixels.bin').open('rb') as f:
            vals.fromfile(f, 2*W*H*CASES)
    for n in range(CASES):
        errors = []
        zero_leaks = 0
        calls = vals[(CASES+n)*W*H:(CASES+n+1)*W*H]
        if n in (3,4,5):
            assert max(calls)==0
        else:
            assert min(calls)>=0 and max(calls)==8
        for y in range(H):
            for x in range(W):
                ref = expected(x,y,n)
                value = vals[(n*H+y)*W+x]
                assert math.isfinite(value) and value >= 0
                err = abs(value-ref)
                errors.append(err)
                zero_leaks += ref < 1e-7 and value > 1e-6
        rms = math.sqrt(sum(e*e for e in errors)/len(errors))
        peak = max(errors)
        print(f'mode {n}: rms {rms:.6f}  peak {peak:.6f}  dark leaks {zero_leaks}')
        assert not zero_leaks
        if n in (0,1,3,4,5):
            assert peak < 5e-5
        else:
            # These are absolute integrals in units of constant source per metre.
            assert rms < .012 and peak < .095
    print(f'PASS: {W*H*CASES} pixels including clear, blocked, receiver, opacity and shifted-camera cases')


if __name__ == '__main__':
    test_cloud_gap_silhouette_vulkan()
