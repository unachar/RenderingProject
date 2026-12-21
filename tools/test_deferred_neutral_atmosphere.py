"""Differential Vulkan test for the actual Deferred atmosphere reconstruction.
DXC, VULKAN_INCLUDE and VK_ICD_FILENAMES can select local tools/CPU device.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
HLSL = ROOT / 'shader/hlsl'
PREFIX = '''
cbuffer Params : register(b0) { float4 LensParams1, AtmosphereCamera; uint4 Config; };
Texture2D<float> DepthTexture : register(t0);
Texture2D<float4> AtmosphereTexture : register(t1);
RWStructuredBuffer<float4> Result : register(u0);
RWStructuredBuffer<uint2> Counts : register(u1);
static uint2 reads;
float ReadDepth(int3 p) { ++reads.x; return DepthTexture.Load(p); }
float4 ReadMedia(int3 p) { ++reads.y; return AtmosphereTexture.Load(p); }
'''
ENTRY = '''
[numthreads(64,1,1)] void main(uint id : SV_DispatchThreadID) {
    if (id >= Config.x * Config.y) return;
    uint2 p = uint2(id % Config.x, id / Config.x);
    float2 uv = (p + .5f) / (float2)Config.xy;
    float d = DepthTexture.Load(int3(p,0));
    bool bg = (Config.z==1) || (Config.z==2 ? false : d<=0);
    reads = 0;
    Result[id] = SampleAtmosphereMediaBilateral(uv, int2(p), bg ? 0 : d, bg);
    Counts[id] = reads;
}
'''


def test_deferred_neutral_atmosphere():
    shader = (HLSL/'DeferredLightingPS.hlsl').read_text('utf-8-sig')
    consumer = shader[shader.index('float4 SampleAtmosphereMediaBilateral('):]
    consumer = consumer[:consumer.index('\n}') + 2]
    previous, count = re.subn(r'\[branch\]\s*if\s*\(LensParams1\.z > 0\.5f\)\s*'
                              r'\{\s*return float4\(0\.0f, 0\.0f, 0\.0f, 1\.0f\);\s*\}', '', consumer)
    assert count == 1, 'missing explicit producer-neutral fallback'
    cpp = (ROOT/'source/rendering/postprocesspass.cpp').read_text('utf-8-sig')
    # This must be the exact full-RTV clear for this frame, not a setting guess, prior
    # frame or a test of a single texel. No clearing rectangle or other producer here.
    assert cpp.count('deferredAtmosphereWasCleared = true;') == 1
    assert re.search(r'const float atmosphereClear\[4\] = \{0.0f, 0.0f, 0.0f, 1.0f\};\s*'
                     r'm_CommandList->ClearRenderTargetView\(m_GBufferRtvHandles\[atmosphereIndex\], atmosphereClear, 0, nullptr\);\s*'
                     r'deferredAtmosphereWasCleared = true;', cpp)
    assert 'bool deferredAtmosphereWasCleared = false;' in cpp
    assert 'params.Quality[6].z = deferredAtmosphereWasCleared && atmosphereHandle.ptr != 0 ? 1.0f : 0.0f;' in cpp

    with tempfile.TemporaryDirectory(prefix='deferred-atmo-') as tmp:
        wd = Path(tmp)
        def run(args): subprocess.run(list(map(str,args)), check=True, cwd=wd)
        dxc = os.getenv('DXC','dxc')
        common = [dxc,'-O3','-WX','-Ges','-HV','2018']
        for rt in (False, True):
            for entry in ('main', 'MegaLightsShadePS'):
                run([*common,'-T','ps_6_5' if rt else 'ps_6_0','-E',entry,
                     *(['-DSHADER_RAYTRACING=1'] if rt else []),HLSL/'DeferredLightingPS.hlsl','-Fo','prod.dxil'])
        for tag, src in [('before',previous),('after',consumer)]:
            src = src.replace('DepthTexture.Load(', 'ReadDepth(').replace('AtmosphereTexture.Load(', 'ReadMedia(')
            (wd/'probe.hlsl').write_text(PREFIX + src + ENTRY)
            bindings = []
            for reg,b in [('b0',0),('t0',1),('t1',2),('u0',3),('u1',4)]:
                bindings += ['-fvk-bind-register',reg,'0',str(b),'0']
            run([*common,'-T','cs_6_0','-E','main','-spirv','-fspv-target-env=vulkan1.2',
                 '-fvk-use-dx-layout',*bindings,'probe.hlsl','-Fo',tag+'.spv'])
        h = (TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
                    '(binding<=2?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),2}, {Kind(3),4}}'),
                    ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;')]:
            assert h.count(a)==1
            h = h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        image = (TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'input.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run([os.getenv('CXX','c++'),'-std=c++17','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
             '-I'+str(ROOT/'source'),'-I'+tmp,TOOLS/'deferred_neutral_atmosphere_vulkan.cpp',
             '-l:libvulkan.so.1','-o','run'])
        run([wd/'run'])


if __name__ == '__main__':
    test_deferred_neutral_atmosphere()
