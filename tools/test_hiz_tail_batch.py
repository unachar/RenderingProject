"""Execute the production Hi-Z copy and reduce shaders on real Vulkan textures.
Compare every mip texel in both batching schedules with an independent rational
footprint oracle. HIZ_REFERENCE_SHADER / HIZ_REFERENCE_COPY supply pre-change
HiZReduceCS.hlsl / HiZCopyCS.hlsl; HIZ_BENCH_COPY=1 times the two copy shaders.
DXC, VULKAN_INCLUDE and VK_DRIVER_FILES select the toolchain.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
HLSL = ROOT / 'shader/hlsl'

def main():
    with tempfile.TemporaryDirectory(prefix='hiz-tail-') as folder:
        wd = Path(folder)
        def run(*args):
            subprocess.run(list(map(str, args)), cwd=wd, check=True)
        dxc = os.getenv('DXC', 'dxc')
        shaders = {name: HLSL/(name+'.hlsl') for name in ['HiZCopyCS', 'HiZReduceCS']}
        shaders['reference'] = os.getenv('HIZ_REFERENCE_SHADER', shaders['HiZReduceCS'])
        shaders['referenceCopy'] = os.getenv('HIZ_REFERENCE_COPY', shaders['HiZCopyCS'])
        if os.getenv('HIZ_BENCH_COPY') == '1' and not os.getenv('HIZ_REFERENCE_COPY'):
            raise RuntimeError('HIZ_BENCH_COPY requires an explicit HIZ_REFERENCE_COPY')
        for name, shader in shaders.items():
            args = [dxc, '-T', 'cs_6_0', '-E', 'main', '-O3', '-WX', '-Ges', shader]
            run(*args, '-Fo', name+'.dxil')
            run(*args, '-spirv', '-fspv-target-env=vulkan1.2', '-fvk-use-dx-layout',
                '-fvk-t-shift', 1, 0, '-fvk-u-shift', 2, 0, '-Fo', name+'.spv')

        header = (TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for old, new in [
            ('class Harness {', 'struct Harness {'),
            ('LayoutBinding, 7>', 'LayoutBinding, 6>'),
            (' : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', ' : (binding == 1 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);'),
            ('{{Kind(0), 1}, {Kind(1), 6}}', '{{Kind(0),1},{Kind(1),1},{Kind(2),4}}'),
            ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
            ('desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT', 'desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT')
        ]:
            assert header.count(old) == 1, old
            header = header.replace(old, new)
        (wd/'harness.inc').write_text(header)
        run(os.getenv('CXX', 'c++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
            '-I'+os.getenv('VULKAN_INCLUDE', '/usr/include'), '-I'+str(ROOT/'source'), '-I'+folder,
            TOOLS/'hiz_tail_batch_vulkan.cpp', '-l:libvulkan.so.1', '-o', 'run')
        run(wd/'run')

if __name__ == '__main__':
    main()
