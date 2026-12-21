"""Full meshlet cull reference vs packed wave statistics on a Vulkan CPU device.
Optional MESHLET_PACK_BENCH=1 also times uninstrumented alternating dispatches.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
SHADERS = ROOT/'shader/hlsl'

def reference(src):
    # Freeze the former classification and reduction independently of the new encoding.
    src=src.replace('uint outcome = 0u;','uint frustumCulled=0u, coneCulled=0u, occlusionCulled=0u; bool visible=false;')
    for k,old in [('1u','frustumCulled=1u'),('1u << 7u','coneCulled=1u'),
                  ('1u << 14u','occlusionCulled=1u'),('1u << 21u','visible=true')]:
        key='outcome = '+k+';'
        assert src.count(key)==1
        src=src.replace(key,old+';')
    src=src[:src.index('        // Other fields come directly')]+src[src.index('    }',src.index('Candidates[index].z = item.z;')):]
    src,n=re.subn(r'(            item.z = [1345]u;)',r'\1\n            Candidates[index] = item;',src)
    assert n==4
    a=src.index('    // The 64-thread group')
    b=src.index('    if (waveVisibleCount',a)
    return src[:a]+'''
    StatWaveSum(16, frustumCulled);
    StatWaveSum(20, coneCulled);
    StatWaveSum(24, occlusionCulled);
    const uint waveVisibleCount=WaveActiveCountBits(visible);
'''+src[b:]


def main():
    shader=SHADERS/'MeshletCullingCS.hlsl'
    src=shader.read_text(encoding='utf-8-sig')
    assert '[numthreads(64, 1, 1)]' in src
    with tempfile.TemporaryDirectory(prefix='meshlet-wave-results-') as td:
        wd=Path(td)
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('VkDescriptorSetLayoutBinding, 7','VkDescriptorSetLayoutBinding, 9'),
         ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', 'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==8?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
         ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),7},{Kind(8),1}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),
         ('VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;', 'VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;')]:
            assert h.count(a)==1;h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        pyramid=(TOOLS/'gpu_occlusion_group_stats.cpp').read_text()
        pyramid=pyramid[pyramid.index('struct Pyramid {'):pyramid.index('using U4=')]
        pyramid=pyramid.replace('up.dstBinding=6;', 'up.dstBinding=8;').replace('values.push_back(v);','values.push_back(kind==5?(x<W/2?0.f:.9f):v);')
        (wd/'image.inc').write_text(pyramid)
        args=[os.getenv('DXC','dxc'),'-I',SHADERS,'-E','main','-Ges','-WX','-O3']
        regs='b0 t0 t4 t5 t8 u0 u1 u2 t9 t1 t2 t3 t6 t7 t10 u3 u4'.split()
        binds=[a for i,r in enumerate(regs) for a in ['-fvk-bind-register',r,'0',str(i),'0']]
        def run(*args):subprocess.run(args,check=True,cwd=wd)
        (wd/'old.hlsl').write_text(reference(src))
        for name,source in [('old',wd/'old.hlsl'),('new',shader)]:
            for profile in ['cs_6_0','cs_6_5','cs_6_6']:
                run(*args,'-T',profile,source,'-Fo','mesh.dxil','-Fc','mesh.ll')
                ll=(wd/'mesh.ll').read_text()
                assert len(re.findall(r'call i32 @dx.op.waveActiveOp.i32',ll))==(5 if name=='old' else 3)
                assert len(re.findall(r'call i32 @dx.op.waveAllOp',ll))==(1 if name=='old' else 0)
                stores=[line for line in ll.splitlines() if re.search(r'call void @dx.op.(?:bufferStore|rawBufferStore).i32',line)]
                assert sum(bool(re.search(r'i8 15[,)]',x)) for x in stores)==(4 if name=='old' else 0)
                assert sum('i32 8, i32' in x and bool(re.search(r'i8 1[,)]',x)) for x in stores)==(0 if name=='old' else 1)
            run(*args,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,source,'-Fo',name+'.spv')
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'-I'+td,TOOLS/'meshlet_wave_results_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')


if __name__=='__main__':main()
