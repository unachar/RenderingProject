"""Exercise the production ClusterCullingCS against the full-group traversal on software Vulkan."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'
TOOLS = ROOT / 'tools'


def remove_if(s, marker):
    start = s.index(marker)
    first = s.index('{',start)
    depth = 1
    for n in range(first+1,len(s)):
        depth += int(s[n]=='{')-int(s[n]=='}')
        if depth == 0:
            return s[:start]+s[n+1:]
    raise AssertionError('unclosed conditional')


def test_cluster_lane_demand():
    src = (SH/'ClusterCullingCS.hlsl').read_text()
    marker = 'if (lane >= range.w)'
    assert src.count(marker) == 1 and src.count('GroupMemoryBarrierWithGroupSync();') == 1
    # Reconstruct the previous prefix, retaining the actual production allocator.
    # The native shortcut must neither allocate nor leave a stale fallback instance count.
    start = src.index('\n', src.index('uint commandOffset = '))+1
    end = src.index('    GroupMemoryBarrierWithGroupSync();',start)
    allocator = src[src.index('            uint first',start):src.index('\n        }\n        WriteFallbackCommand',start)]
    old_prefix = '''    if (lane == 0) {
        Accepted = 0;
        FallbackCommands.Store4(commandOffset, OriginalCommands.Load4(commandOffset));
        FallbackCommands.Store2(commandOffset + 16, OriginalCommands.Load2(commandOffset + 16));
        if (NativeSuccess[object] != 0) FallbackCommands.Store(commandOffset + 4, 0);
    }
    uint4 selected = Objects[object];
    uint4 range = selected.y < MeshCount ? Ranges[selected.y] : uint4(0, 0, 0, 0);
    if (lane == 0 && NativeSuccess[object] == 0 && range.y != 0 && range.w != 0) {
''' + allocator + '''
        if (Accepted != 0) FallbackCommands.Store(commandOffset + 4, 0);
    }
'''
    serial = src[:start]+old_prefix+src[end:]
    if not os.getenv('CLUSTER_NATIVE_BENCH'):
        serial = remove_if(serial, marker)
    harness = (TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    for a,b in [('class Harness {','struct Harness {'),('VkDescriptorSetLayoutBinding, 7','VkDescriptorSetLayoutBinding, 13'),
                ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
                 'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==12?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
                ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),11},{Kind(12),1}}'),
                ('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;')]:
        assert harness.count(a)==1
        harness = harness.replace(a,b)
    image = (TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
    with tempfile.TemporaryDirectory(prefix='cluster-lane-') as directory:
        wd = Path(directory)
        env = {**os.environ,'XDG_CACHE_HOME':str(wd/'vk-cache')}
        def run(cmd): subprocess.run(list(map(str,cmd)), cwd=wd, env=env, check=True)
        (wd/'harness.inc').write_text(harness)
        (wd/'image.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        (wd/'original.hlsl').write_text(serial)
        args = [os.getenv('DXC','dxc'),'-E','main','-T','cs_6_0','-O3','-Ges','-WX','-I',SH]
        regs='b0 t0 t1 t2 t3 t6 t7 t8 t10 u0 u2 u4 t9 t4 t5 u1 u3'.split()
        binds=[arg for i,reg in enumerate(regs) for arg in ['-fvk-bind-register',reg,'0',str(i),'0']]
        for tag, path in [('original',wd/'original.hlsl'),('candidate',SH/'ClusterCullingCS.hlsl')]:
            run([*args,path,'-Fo',tag+'.dxil'])
            run([*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,path,'-Fo',tag+'.spv'])
        run([os.getenv('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra','-Werror','-pedantic',
             '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+str(wd),
             TOOLS/'cluster_lane_demand_vulkan.cpp','-l:libvulkan.so.1','-o','test'])
        run([wd/'test'])


if __name__=='__main__':
    test_cluster_lane_demand()
