"""Check DXR candidate hit/status/transmittance and actual attribute requests in a mocked triangle stream.
Software Vulkan runs the real HLSL evaluator against instrumented buffer-backed vertices/texels. It does not
trace hardware rays. DXC/VULKAN_INCLUDE select the local toolchain. BACKFACE_BENCH=1 enables a software timing.
"""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'


def check(w):
    def run(*args):
        subprocess.run(list(map(str,args)),cwd=w,env={**os.environ,'XDG_CACHE_HOME':str(w/'cache')},check=True)
    material=(SH/'RayShadowMaterial.hlsli').read_text()
    code=material[material.index('uint3 RayShadowTriangleIndices('):material.index('// マテリアル対応の影レイ。戻り値')]
    old=code[:code.index('// Match the original normal-length guards')]+(TOOLS/'ray_shadow_backface_legacy.hlsli').read_text()
    (w/'probe.hlsl').write_text((TOOLS/'ray_shadow_backface_probe.hlsl').read_text())
    dxc=os.environ.get('DXC','dxc')
    for tag,source in [('old',old),('now',code)]:
        (w/'candidate.inc').write_text(source)
        for mode,flags in [('ieee',['-Gis']),('fast',[])]:
            a=[dxc,'-WX','-O3','-Ges','-E','Verify','-T','cs_6_5','-I',SH,'-HV','2021',*flags]
            run(*a,'probe.hlsl','-Fo',tag+mode+'.dxil')
            run(*a,'-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register','b0','0','0','0',
                '-fvk-bind-register','t0','0','1','0','-fvk-bind-register','u0','0','4','0','probe.hlsl','-Fo',tag+mode+'.spv')
    (w/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
    run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+str(w),
        '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),TOOLS/'ray_shadow_backface_vulkan.cpp',
        '-l:libvulkan.so.1','-o','run')
    run(w/'run')


def test_backface():
    with tempfile.TemporaryDirectory(prefix='ray-shadow-backface-') as d:
        check(Path(d))


if __name__=='__main__':test_backface()
