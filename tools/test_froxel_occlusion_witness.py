"""Compare a prior froxel's geometric shadow bit with a same-world-ray witness.
Linux/software Vulkan, real R14 cloud cache/layout, controlled caster. The
same-ray result is an oracle, not a free implementation for a previous TLAS.
"""
import os
import subprocess
import tempfile
from pathlib import Path
from test_froxel_sun_grid_motion import build_hlsl
from test_sun_grid_temporal import ROOT, CLOUD, TOOLS, SHADERS, host, function


def test_froxel_occlusion_witness():
    with tempfile.TemporaryDirectory(prefix='froxel-witness-') as d:
        p = Path(d)
        src = build_hlsl().split('[numthreads(64,1,1)] void Probe(uint3 gid : SV_DispatchThreadID)')[0]
        assert 'float Blend(' in src and 'ReadHistory(' in src
        src = src[:src.index('float2 Fetch(int2 pixel)')] + src[src.index('float Blend('):]
        src = src.replace('RWStructuredBuffer<float2> History', 'RWStructuredBuffer<float4> History')
        fog = (SHADERS/'AdvancedEffectsCS.hlsl').read_text(encoding='utf-8-sig')
        sample = (TOOLS/'froxel_occlusion_witness.hlsl').read_text().replace('@HASH@',function(fog,'float Hash('))
        (p/'witness.hlsl').write_text(src + sample)
        (p/'host.inc').write_text(host())
        (p/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        for entry in ['Write','Probe']:
            subprocess.run([os.getenv('DXC','dxc'),'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                            '-T','cs_6_0','-E',entry,'-HV','2021','-WX','-Ges','-O3','witness.hlsl',
                            '-Fo',entry+'.spv'],cwd=p,check=True)
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+str(p),'-I'+str(CLOUD),
                        '-I'+str(ROOT/'source'),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        TOOLS/'froxel_occlusion_witness.cpp','-l:libvulkan.so.1','-o',p/'run'],check=True)
        subprocess.run([p/'run'],cwd=p,check=True)


if __name__=='__main__':
    test_froxel_occlusion_witness()
