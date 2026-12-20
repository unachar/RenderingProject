"""Same-budget moving-wind schedule experiment; CPU Vulkan, not an engine frame.
Run as tools/test_sun_grid_temporal.py (DXC, VULKAN_INCLUDE, optional VK_DRIVER_FILES).
The production producer/receiver and actual host command groups are shared with
that test. Only the experimental writer's within-tile row address changes.
"""
import os
import subprocess
import tempfile
from pathlib import Path
import test_sun_grid_temporal as temporal

TOOLS = temporal.TOOLS
ROW = '(groupId.y * RowStride + RowPhase) * 8 + groupThread.y'
# Leave the last partial 32-row tile untouched, even for e.g. 137 rows, so
# dispatch dimensions, writes/phase and tail guards are identical to production.
WOVEN = ('((RowStride==4 && (groupId.y+1)*32<=N()) ? '
         'groupId.y*32+4*groupThread.y+RowPhase : (' + ROW + '))')


def test_wind_weave():
    with tempfile.TemporaryDirectory(prefix='shaft-wind-weave-') as d:
        p = Path(d)
        (p/'host.inc').write_text(temporal.host())
        (p/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        shader = temporal.shader()
        assert shader.count(ROW) == 1
        for variant, entry, src in [('prod', 'Write', shader), ('probe', 'Probe', shader),
                                     ('weave', 'Write', shader.replace(ROW, WOVEN))]:
            (p/'fixture.hlsl').write_text(src)
            subprocess.run([os.getenv('DXC', 'dxc'), '-spirv', '-fspv-target-env=vulkan1.2',
                            '-fvk-use-dx-layout', '-T','cs_6_0','-E',entry,'-HV','2021','-WX','-Ges','-O3',
                            'fixture.hlsl','-Fo',variant+'.spv'], cwd=p, check=True)
        subprocess.run([os.getenv('CXX','c++'), '-std=c++20','-O2','-I'+str(p),'-I'+str(temporal.CLOUD),
                        '-I'+str(temporal.ROOT/'source'),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        TOOLS/'sun_grid_wind_weave_fixture.cpp','-l:libvulkan.so.1','-o',p/'run'], check=True)
        subprocess.run([p/'run'], cwd=p, check=True)


if __name__ == '__main__':
    test_wind_weave()
