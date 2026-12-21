"""Production MegaLights coarse/fine list differential on software Vulkan.

Set DXC, VULKAN_INCLUDE and VK_DRIVER_FILES for the chosen compiler/ICD. Optional
MEGALIGHTS_COARSE_BENCH=1 runs fenced, interleaved coarse-only medians (not game frame times).
"""
from pathlib import Path
import os
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
SHADERS = ROOT / 'shader/hlsl'
FILE = SHADERS / 'MegaLightsGridCS.hlsl'


def main():
    source = FILE.read_text(encoding='utf-8')
    start = source.index('#if !defined(USE_SM610)\nstruct MLCoarseMaskPacket')
    end = source.index('// --------', source.index('void CoarseCull', start))
    # Removing only these three guarded additions reconstructs the original production path.
    coarse, blocks = re.subn(r'^#if !defined\(USE_SM610\)\n.*?^#endif\n', '',
                             source[start:end], flags=re.M | re.S)
    assert blocks == 3 and 'MLCoarseMaskPacket' not in coarse and 'bulkMask' not in coarse
    legacy = source[:start] + coarse + source[end:]
    dxc = os.environ.get('DXC', 'dxc')
    with tempfile.TemporaryDirectory(prefix='ml-coarse-') as temp:
        wd = Path(temp)

        def run(*args):
            subprocess.run(list(map(str, args)), cwd=wd, check=True)

        old = wd / 'old.hlsl'
        old.write_text(legacy, encoding='utf-8')
        # Some SDKs do not yet ship a 6.10 compiler. Compare complete preprocessed SM6.10
        # sources; this checks that its dedicated wave32 and large-LDS paths were not changed.
        for flags in [[], ['-D', 'USE_SM610_LARGE_GSM']]:
            token_lists = []
            for shader in (old, FILE):
                run(dxc, '-P', '-Fi', 'expanded.hlsl', '-D', 'USE_SM610', *flags,
                    '-T', 'cs_6_5', '-I', SHADERS, shader)
                lines = (wd/'expanded.hlsl').read_text().splitlines()
                token_lists.append(' '.join(l for l in lines if not l.startswith('#line')).split())
            assert token_lists[0] == token_lists[1]

        args = [dxc, '-T', 'cs_6_5', '-Ges', '-WX', '-O3', '-I', SHADERS]
        bindings = []
        for i, reg in enumerate(['b0', 't1', 'u0', 'u1', 'u2', 'u3', 'u4', 'u5', 'u6', 't0']):
            bindings.extend(['-fvk-bind-register', reg, '0', i, '0'])
        for tag, shader, entry in [('old', old, 'CoarseCull'), ('new', FILE, 'CoarseCull'),
                                   ('fine', FILE, 'FineCull')]:
            run(*args, '-E', entry, shader, '-Fo', tag+'.dxil')
            run(*args, '-E', entry, '-spirv', '-fspv-target-env=vulkan1.2',
                '-fvk-use-dx-layout', *bindings, shader, '-Fo', tag+'.spv')

        h = (TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for before, after in [
                ('class Harness {', 'struct Harness {'),
                ('VkDescriptorSetLayoutBinding, 7', 'VkDescriptorSetLayoutBinding, 9'),
                ('{{Kind(0), 1}, {Kind(1), 6}}', '{{Kind(0),1},{Kind(1),8}}'),
                ('>> passes) {', '>> passes, uint32_t gy=1, uint32_t gz=1) {'),
                ('vkCmdDispatch(command, groups, 1, 1)', 'vkCmdDispatch(command, groups, gy, gz)')]:
            assert h.count(before) == 1
            h = h.replace(before, after)
        (wd/'harness.inc').write_text(h)
        tile_test = (TOOLS/'megalights_tile_mask_vulkan.cpp').read_text()
        (wd/'grid.inc').write_text(tile_test[tile_test.index('struct Grid {'):
                                             tile_test.index('constexpr U W=')])
        run(os.getenv('CXX', 'c++'), '-std=c++17', '-O2', '-Wall', '-Wextra', '-Werror',
            '-pedantic', '-I'+os.environ.get('VULKAN_INCLUDE', '/usr/include'),
            '-I'+str(ROOT/'source'), '-I'+str(wd), TOOLS/'megalights_coarse_masks_vulkan.cpp',
            '-l:libvulkan.so.1', '-o', 'probe')
        run(wd/'probe')


if __name__ == '__main__':
    main()
