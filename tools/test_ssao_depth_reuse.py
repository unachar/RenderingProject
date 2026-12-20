"""A/B a rejected world-position tile against the existing production SSAO.
One cached world position per lane removed depth reads but lost time on
software Vulkan. Do not enable the candidate based on its tap count alone.
Real 2D texture inputs and full-precision outputs.
Set DXC, VULKAN_INCLUDE and VK_DRIVER_FILES; SSAO_BENCH=1 times both actual
uninstrumented shader bodies (submit + wait on software, not native timings).
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / 'tools'
PROD = ROOT / 'shader/hlsl/SsaoVisibilityBitmaskCS.hlsl'


def fixture(s, counts):
    s = s.replace('RWTexture2D<float> OutOcclusion', 'RWStructuredBuffer<float> OutOcclusion')
    s = s.replace('OutOcclusion[pixel]', 'OutOcclusion[pixel.y * FullExtent.x + pixel.x]')
    if counts:
        pos = s.index('float3 ReconstructWorldPosition(')
        s = s[:pos] + '''
RWStructuredBuffer<uint> Counters : register(u1);
static uint readDepth;
float LoadCounted(int3 coord) { ++readDepth; return InputDepth.Load(coord); }
''' + s[pos:].replace('InputDepth.Load(', 'LoadCounted(')
        s = s.replace('void main(', 'void Evaluate(')
        args = 'id, lane' if 'SV_GroupThreadID' in s else 'id'
        s += '''
[numthreads(8,8,1)] void Count(uint3 id:SV_DispatchThreadID,uint3 lane:SV_GroupThreadID) {
    readDepth=0;
    Evaluate(''' + args + ''');
    Counters[id.y*((FullExtent.x+7)/8*8)+id.x]=readDepth;
}
'''
    return s


def main():
    dxc = os.environ.get('DXC', 'dxc')
    with tempfile.TemporaryDirectory(prefix='ssao-depth-') as td:
        wd = Path(td)
        def run(*args):
            subprocess.run(list(map(str,args)), cwd=wd, check=True)
        for tag, file in [('old', PROD), ('new', TOOLS/'ssao_group_surface_candidate.hlsl')]:
            for counts in [False, True]:
                (wd/'check.hlsl').write_text(fixture(file.read_text(), counts))
                args = [dxc,'-T','cs_6_0','-E','Count' if counts else 'main','-WX','-Ges','-O3',
                        '-spirv','-fvk-use-dx-layout','-fspv-target-env=vulkan1.2']
                for i,reg in enumerate(['b0','t0','t1','u0','u1']):
                    args += ['-fvk-bind-register',reg,'0',str(i),'0']
                run(*args, 'check.hlsl', '-Fo',tag + ('-count' if counts else '') + '.spv')
            run(dxc,'-T','cs_6_0','-E','main','-WX','-Ges','-O3',file,'-Fo',tag+'.dxil')
        header = (TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),
                    ('LayoutBinding, 7>', 'LayoutBinding, 5>'),
                    ('VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', '(binding<=2?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),2}, {Kind(3),2}}'),
                    ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
                    ('>> passes) {','>> passes, unsigned groupsY) {'),
                    ('vkCmdDispatch(command, groups, 1, 1);','vkCmdDispatch(command, groups, groupsY, 1);')]:
            assert header.count(a)==1
            header=header.replace(a,b)
        (wd/'harness.inc').write_text(header)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'input.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+td,
            TOOLS/'ssao_depth_reuse_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')

if __name__=='__main__':
    main()
