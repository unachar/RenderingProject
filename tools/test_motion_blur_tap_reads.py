"""Resolve / ResolveHalf: differential software Vulkan pixels + depth-gated neighbor fetches.
Run with DXC and VULKAN_INCLUDE; optional MOTION_REFERENCE=path/to/unmodified/AdvancedEffectsCS.hlsl.
DXIL uses the original production entry points and bindings. The Vulkan fixture maps integer texel
accesses to linear buffers and instruments two counters. It does not measure a hardware frame.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / "shader/hlsl"
FILE = SHADERS / "AdvancedEffectsCS.hlsl"


def section(src, start, end):
    a = src.index(start)
    return src[a:src.index(end, a)]


def reference(body):
    a = body.index('\n', body.index('float sampleDepth =')) + 1
    b = body.index('                sum += PostA[samplePixel]', a)
    return body[:a] + '''                float2 sampleVelocity = SceneVelocity[samplePixel].zw * Extent.xy * MotionBlurParams.x;
                bool behind = sampleDepth <= centerDepth + 0.00002f;
                float reach = sqrt(dot(sampleVelocity, sampleVelocity)) * 0.5f;
                float dist = abs(t) * velocityLength;
                float weight = behind ? 1 : saturate(reach - dist + 1);
''' + body[b:]


def fixture(src, old=False):
    body = section(src, "float4 ResolvePixel(", "// -------------------------------------------------------------------")
    if old:
        body = reference(body)
    # Separate conditional velocity loads from required reads for scene depth/color.
    for expr, replacement in {
        'SceneDepth[samplePixel]': 'ReadTapDepth(samplePixel)',
        'SceneVelocity[samplePixel]': 'ReadTapVelocity(samplePixel)',
        'SceneDepth[id.xy]': 'Depth[Ix(id.xy)]',
        'SceneVelocity[id.xy]': 'Vel[Ix(id.xy)]',
        'PostA[id.xy]': 'Color[Ix(id.xy)]',
        'PostA[samplePixel]': 'Color[Ix(samplePixel)]',
    }.items():
        assert body.count(expr) == 1, expr
        body = body.replace(expr, replacement)

    full = section(src, "void Resolve(uint3", "    [numthreads").replace('PostBOut[id.xy]', 'Out[Ix(id.xy)]')
    half = section(src, "void ResolveHalf(uint3", '}[numthreads') + '}'
    half = half.replace('HalfResolveOutput[id.xy]', 'Out[id.y * HalfWidth + id.x]')
    return '''
cbuffer Params : register(b0) { uint4 Extent, Features; float4 MotionBlurParams, LocalExposureParams, ExposureParams; };
StructuredBuffer<float4> Color : register(t0); StructuredBuffer<float> Depth : register(t1);
StructuredBuffer<float4> Vel : register(t2); RWStructuredBuffer<float4> Out : register(u0);
RWStructuredBuffer<uint2> Counts : register(u1); StructuredBuffer<float> ExposureState : register(t3);
uint Ix(uint2 p){return p.y*Extent.x+p.x;}
static uint depths, velocities;
float ReadTapDepth(uint2 p){++depths;return Depth[Ix(p)];}
float4 ReadTapVelocity(uint2 p){++velocities;return Vel[Ix(p)];}
#define HalfWidth ((Extent.x+1u)/2u)
#define HalfHeight ((Extent.y+1u)/2u)
''' + section(src, "float Hash(", "float3 ViewRay(") + section(
        (SHADERS/"LocalExposure.hlsli").read_text(), "float EvaluateLocalExposure(", "#endif"
    ) + section(src, "float CurrentExposure(", "// -------------------------------------------------------------------") + body + full + half + '''
[numthreads(8,8,1)] void Run(uint3 id:SV_DispatchThreadID) {
    uint2 dims=Features.w!=0?uint2(HalfWidth,HalfHeight):Extent.xy;
    if(any(id.xy>=dims)) return;
    depths=0; velocities=0;
    if(Features.w!=0) ResolveHalf(id); else Resolve(id);
    Counts[id.y*dims.x+id.x]=uint2(depths,velocities);
}
'''


def require_dxil_guard(asm):
    # A foreground depth must dominate the second velocity load in the loop, not merely its sqrt.
    blocks = re.split(r'^; <label>:\d+.*?$', asm, flags=re.M)
    def loads(block, handle):
        return re.findall(r'call .*?@dx\.op\.textureLoad\.f32\(i32 66, %dx.types.Handle '+handle+r',', block)
    depth = re.search(r'(%\d+) = call .*?@dx\.op\.createHandle\(i32 57, i8 0, i32 (\d+), i32 1, i1 false\)', asm)
    vel = re.search(r'(%\d+) = call .*?@dx\.op\.createHandle\(i32 57, i8 0, i32 (\d+), i32 2, i1 false\)', asm)
    assert depth and vel and len(loads(asm, depth[1])) == len(loads(asm, vel[1])) == 2
    loop_depth, = (b for b in blocks if loads(b, depth[1]) and 'fcmp' in b and 'br i1' in b)
    assert not loads(loop_depth, vel[1]), 'DXIL still fetches every tap velocity before testing its depth'
    foreground, = (b for b in blocks if loads(b, vel[1]) and 'Sqrt(value)' in b and 'br label' in b)
    assert 'Saturate(value)' in foreground


def main():
    src = FILE.read_text(encoding='utf-8-sig')
    oldfile = os.getenv("MOTION_REFERENCE")
    ref = Path(oldfile).read_text(encoding='utf-8-sig') if oldfile else src
    dxc = os.environ.get("DXC", "dxc")
    with tempfile.TemporaryDirectory(prefix='motion-tap-') as temp:
        wd = Path(temp)
        def run(cmd):
            subprocess.run(list(map(str, cmd)), cwd=wd, check=True, env={**os.environ, "XDG_CACHE_HOME": str(wd/'cache')})
        for entry in ('Resolve', 'ResolveHalf'):
            for profile, flags in [('cs_6_0', ['-DFOG_NO_RAY_QUERY=1']), ('cs_6_5', [])]:
                run([dxc, '-E', entry, '-T', profile, *flags, '-HV', '2021', '-Ges', '-WX', '-O3', FILE, '-Fo', 'prod.dxil', '-Fc', 'prod.ll'])
                require_dxil_guard((wd/'prod.ll').read_text())
        print("Production DXIL: conditional neighboring velocity load in all 4 permutations.")
        for tag, shader in [('before', fixture(ref, old=not oldfile)), ('after', fixture(src))]:
            (wd/'fixture.hlsl').write_text(shader)
            args = [dxc, '-spirv', '-fspv-target-env=vulkan1.2', '-fvk-use-dx-layout', '-E', 'Run', '-T', 'cs_6_0', '-HV', '2021', '-WX','-O3']
            for i, reg in enumerate(('b0','t0','t1','t2','u0','u1','t3')):
                args += ['-fvk-bind-register', reg, '0', str(i), '0']
            run(args+['fixture.hlsl', '-Fo', tag+'.spv'])
        harness = (ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('>> passes) {','>> passes, unsigned groupsY) {'), ('vkCmdDispatch(command, groups, 1, 1);','vkCmdDispatch(command, groups, groupsY, 1);')]:
            assert harness.count(a)==1
            harness=harness.replace(a,b)
        (wd/'harness.inc').write_text(harness)
        run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
             '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+str(wd),
             ROOT/'tools/motion_blur_tap_reads_vulkan.cpp', '-l:libvulkan.so.1', '-o', 'run'])
        run([wd/'run'])


if __name__ == '__main__':
    main()
