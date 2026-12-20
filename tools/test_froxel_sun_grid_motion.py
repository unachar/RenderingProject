"""Moving camera/cloud temporal histories over the real host cloud shadow layout.
Run with DXC + VULKAN_INCLUDE + CPU Vulkan as in test_sun_grid_temporal.py.
Isolates a finite orthographic froxel slab, two controlled cloud layers and one
moving rectangular shadow caster. Current and old layouts share previous
history, scene state, rays and pose. Not a full frame or a native GPU timing.
"""
import argparse
from pathlib import Path
import os
import subprocess
import tempfile

from test_sun_grid_temporal import CLOUD, ROOT, SHADERS, TOOLS, function, host, section, shader


def build_hlsl():
    fog = (SHADERS / 'AdvancedEffectsCS.hlsl').read_text(encoding='utf-8-sig')
    # Keep default .9 and logarithmic center spacing in the receiver fixture
    # synchronized with the host. User-adjustable alternatives are not tested.
    host_fog = (ROOT/'source/rendering/advancedeffects.h').read_text(encoding='utf-8-sig')
    assert 'float FogHistoryWeight = 0.9f;' in host_fog and '0.5f * nearDistance * ratio' in host_fog
    med = (SHADERS / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    # Production cloud writer, grid-lookup and two-layer analytic density from
    # the shared cache fixture, with a new receiver and physical history lookup.
    src = shader().split('[numthreads(64,1,1)] void Probe')[0]
    add = (TOOLS / 'froxel_sun_grid_motion.hlsl').read_text()
    add = add.replace('@CLOUD_PATH@', section(med, 'struct CloudShaftPath', '\n#endif\n\n#ifndef CLOUD_MEDIUM_NO_SCENE_LIGHTS'))
    add = add.replace('@CLOUD_VIS@', function(fog, 'float FroxelCloudVisibility('))
    add = add.replace('@HISTORY_UV@', function(fog, 'bool TryFroxelHistory('))
    add = add.replace('@HISTORY_BLEND@', section(fog, '            if (CloudTrace.z > 0.5 && CloudTemporal.w > 0)',
                                               '\n        }\n    }\n    FroxelOut[id]'))
    return src + add


def test_froxel_sun_grid_motion(verify_baseline=False):
    with tempfile.TemporaryDirectory(prefix='froxel-grid-motion-') as d:
        p = Path(d)
        (p / 'host.inc').write_text(host())
        (p / 'harness.inc').write_text((TOOLS / 'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        (p / 'motion.hlsl').write_text(build_hlsl())
        for entry in ('Write', 'Probe'):
            subprocess.run([os.getenv('DXC', 'dxc'), '-spirv', '-fspv-target-env=vulkan1.2', '-fvk-use-dx-layout',
                            '-T', 'cs_6_0', '-E', entry, '-HV', '2021', '-WX', '-Ges', '-O3', 'motion.hlsl',
                            '-Fo', entry + '.spv'], cwd=p, check=True)
        subprocess.run([os.getenv('CXX', 'c++'), '-std=c++20', '-O2', '-I'+str(p), '-I'+str(CLOUD),
                        '-I'+str(ROOT/'source'), '-I'+os.getenv('VULKAN_INCLUDE', '/usr/include'),
                        TOOLS/'froxel_sun_grid_motion.cpp', '-l:libvulkan.so.1', '-o', p/'run'], check=True)
        subprocess.run([p/'run'] + (['--verify-r14-baseline'] if verify_baseline else []), cwd=p, check=True)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--verify-r14-baseline', action='store_true',
                        help='Also assert the observed R14 failure modes; not a quality target for future fixes.')
    test_froxel_sun_grid_motion(parser.parse_args().verify_r14_baseline)
