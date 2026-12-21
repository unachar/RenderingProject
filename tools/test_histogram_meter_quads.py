"""Verify production metering against the unbatched 16x16 reference. Set DXC and VULKAN_INCLUDE.
Optional --bench runs alternating Vulkan timestamps (software numbers are not target GPU totals).
"""
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT/'shader/hlsl'
TOOLS = ROOT/'tools'


def main():
    shader = SHADERS/'AdvancedEffectsCS.hlsl'
    src = shader.read_text()
    a = src.index('uint ExposureMeterBin(')
    b = src.index('[numthreads(64, 1, 1)] void ExposureAdapt', a)
    old = src[:a]+(TOOLS/'histogram_metering_reference.hlsli').read_text()+'\n'+src[b:]
    dxc = os.environ.get('DXC','dxc')
    with tempfile.TemporaryDirectory(prefix='hist-meter-') as tmp:
        wd=Path(tmp)
        def run(*args):
            subprocess.run(list(map(str,args)),cwd=wd,check=True,env={**os.environ,'XDG_CACHE_HOME':tmp+'/cache'})
        for entry in ('HistogramBuild','ExposureAdapt'):
            for profile, flags in [('cs_6_0',['-DFOG_NO_RAY_QUERY=1']),('cs_6_5',[])]:
                run(dxc,'-T',profile,'-E',entry,'-HV','2021','-O3','-Ges','-WX',*flags,shader,'-Fo','entry.dxil')
        for name, base in [('old',old),('quad',src)]:
            for count in (False,True):
                s=base
                if count:
                    # Independent global counter; do not include this variant in timings.
                    s,n=re.subn(r'InterlockedAdd\(SharedHistogram\[bin\], ([^\n]*?)\);',
                        r'{ InterlockedAdd(SharedHistogram[bin], \1); InterlockedAdd(MeterCalls[0], 1u); }',s)
                    assert n==1
                    s='[[vk::binding(4)]] RWStructuredBuffer<uint> MeterCalls : register(u9);\n'+s
                for i,decl in enumerate(['cbuffer AdvancedConstants','Texture2D<float4> PostA :',
                                         'RWStructuredBuffer<uint> Histogram','RWStructuredBuffer<float> ExposureState']):
                    assert s.count(decl)==1
                    s=s.replace(decl,f'[[vk::binding({i})]] '+decl)
                (wd/'fixture.hlsl').write_text(s)
                run(dxc,'-spirv','-T','cs_6_0','-E','HistogramBuild','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-DFOG_NO_RAY_QUERY=1','-I',SHADERS,'-HV','2021','-O3','-WX','-Ges',
                    '-fvk-b-shift',50,0,'-fvk-t-shift',100,0,'-fvk-u-shift',200,0,'-fvk-s-shift',300,0,
                    'fixture.hlsl','-Fo',name+('Count' if count else '')+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('LayoutBinding, 7>','LayoutBinding, 5>'),
                    ('binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER',
                     'binding==0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==1 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),1}, {Kind(2),3}}'),
                    ('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;')]:
            assert h.count(a)==1
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        images=(TOOLS/'bloom_view_visibility_vulkan.cpp').read_text()
        (wd/'image.inc').write_text(images[images.index('using U ='):images.index('int main(')])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
            TOOLS/'histogram_meter_quads_vulkan.cpp','-l:libvulkan.so.1','-o','verify')
        run(wd/'verify')
        if '--bench' in sys.argv:
            run(wd/'verify','bench',os.getenv('HIST_BENCH_WIDTH','1279'))

if __name__=='__main__':
    main()
