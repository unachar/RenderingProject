"""Bit-exact production MegaLights TileSliceMask A/B. CPU Vulkan, actual sampled R32 depth,
unchanged production entry/layout math and strict DXIL; not an RTX timing test.
Set DXC and VULKAN_INCLUDE, and (if needed) VK_DRIVER_FILES for lavapipe.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
SHADERS = ROOT / 'shader/hlsl'
FILE = SHADERS / 'MegaLightsGridCS.hlsl'


def main():
    src = FILE.read_text(encoding='utf-8')
    a = src.index('groupshared uint gs_HasSky;')
    b = src.index('// ----------------', a)
    ref = src[:a] + (TOOLS / 'megalights_tile_mask_reference.hlsli').read_text(encoding='utf-8') + src[b:]
    compiler = os.getenv('DXC', 'dxc')
    with tempfile.TemporaryDirectory(prefix='ml-tile-') as scratch:
        wd = Path(scratch)

        def run(args):
            subprocess.run(list(map(str, args)), cwd=wd, check=True)

        for name, source in [('ref', ref), ('opt', src)]:
            # No resource substitutions in either ordinary GPU shader.
            f = wd / 'grid.hlsl'
            f.write_text(source, encoding='utf-8')
            args = [compiler, '-O3', '-WX', '-Ges', '-I', SHADERS, '-T', 'cs_6_5', '-E', 'TileSliceMask']
            run(args + [f, '-Fo', 'grid.dxil', '-Fc', 'grid.ll'])
            asm = (wd / 'grid.ll').read_text()
            assert asm.count('; Log(value)') == (3 if name == 'ref' else 2)
            assert asm.count('; WaveActiveBit(value,op)') == (2 if name == 'ref' else 1)
            assert asm.count('; TextureLoad(') == 1
            vk = ['-spirv', '-fspv-target-env=vulkan1.2', '-fvk-use-dx-layout']
            for i, reg in enumerate(['b0', 't0', 'u0', 'u7', 't1', 'u1', 'u2', 'u3', 'u4', 'u5', 'u6']):
                vk += ['-fvk-bind-register', reg, '0', str(i), '0']
            run(args + vk + [f, '-Fo', name + '.spv'])

            head = source[:a]
            body = source[a:source.index('// ----------------', a)]
            head += '''
RWStructuredBuffer<uint2> Counts : register(u7);
static uint slices, atomics;
uint CountSlice(float z) { ++slices; return MLSliceFromViewZ(z); }
'''
            body = body.replace('MLSliceFromViewZ(', 'CountSlice(')
            body = body.replace('InterlockedOr(', '++atomics; InterlockedOr(')
            f.write_text(head+body+'''
[numthreads(16,16,1)] void Count(uint3 group:SV_GroupID,uint3 pixel:SV_DispatchThreadID,uint lane:SV_GroupIndex) {
    slices=0; atomics=0;
    TileSliceMask(group,pixel,lane);
    Counts[(group.y*MLGrid.x+group.x)*256+lane]=uint2(slices,atomics);
}
''', encoding='utf-8')
            run(args[:-1] + ['Count'] + vk + [f, '-Fo', name + '-counts.spv'])

        # Reuse the existing CPU-only compute harness and linear sampled-image uploader.
        h = (TOOLS / 'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for before, after in [
            ('class Harness {', 'struct Harness {'), ('LayoutBinding, 7>', 'LayoutBinding, 4>'),
            ('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', '(binding == 1 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
            ('{{Kind(0), 1}, {Kind(1), 6}}', '{{Kind(0), 1}, {Kind(1), 1}, {Kind(2), 2}}'),
            ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
            ('>> passes) {', '>> passes, unsigned groupsY) {'),
            ('vkCmdDispatch(command, groups, 1, 1);', 'vkCmdDispatch(command, groups, groupsY, 1);'),
        ]:
            assert h.count(before) == 1
            h = h.replace(before, after)
        (wd / 'harness.inc').write_text(h)
        image = (TOOLS / 'lens_upsample_tile_vulkan.cpp').read_text()
        (wd / 'sampled_image.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run([os.getenv('CXX', 'c++'), '-std=c++17', '-Wall', '-Wextra', '-Werror', '-pedantic', '-O2',
             '-I' + os.getenv('VULKAN_INCLUDE', '/usr/include'), '-I' + str(ROOT/'source'), '-I' + str(wd),
             TOOLS / 'megalights_tile_mask_vulkan.cpp', '-l:libvulkan.so.1', '-o', 'run'])
        run([wd / 'run'])


if __name__ == '__main__':
    main()
