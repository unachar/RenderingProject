"""Real compute->indirect dispatch + reused mesh draw arguments. MESHLET_INDIRECT_LARGE=1 tests 2M dense records."""
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

T=Path(__file__).resolve().parent
ROOT=T.parent
SH=ROOT/'shader/hlsl'

def main():
    config=ET.parse(ROOT/'config/msbuild/Directory.Build.targets')
    target=next(t for t in config.getroot() if t.get('Name')=='CompilePhase5ShadersBuildMeshDispatchCS')
    assert 'BuildMeshletCullDispatchCS.hlsl' in target.get('Inputs','') and 'BuildMeshletCullDispatchCS.cso' in target.get('Outputs','')
    assert any('BuildMeshletCullDispatchCS.hlsl' in task.get('Command','') for task in target)
    with tempfile.TemporaryDirectory(prefix='meshlet-indirect-') as td:
        d=Path(td);env={**os.environ,'XDG_CACHE_HOME':td}
        def run(*args):subprocess.run(args,cwd=d,env=env,check=True)
        harness=(T/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for old,new in [
            ('class Harness {','struct Harness {'),('VkDescriptorSetLayoutBinding, 7','VkDescriptorSetLayoutBinding, 10'),
            ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
             'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==8?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
            ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),8},{Kind(8),1}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),
            ('VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;', 'VK_BUFFER_USAGE_STORAGE_BUFFER_BIT|VK_BUFFER_USAGE_TRANSFER_SRC_BIT|VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT;'),
            ('void Dispatch(std::initializer_list<std::pair<VkPipeline, uint32_t>> passes)',
             'void Dispatch(std::initializer_list<std::pair<VkPipeline, uint32_t>> passes, VkBuffer args=VK_NULL_HANDLE)'),
            ('barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;', 'barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT;'),
            ('barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;',
             'barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT|VK_ACCESS_INDIRECT_COMMAND_READ_BIT;'),
            ('if (!first) vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,\n                VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,',
             'if(!first)vkCmdPipelineBarrier(command,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT|VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,'),
            ('barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT | VK_ACCESS_SHADER_READ_BIT;',
             'barrier.srcAccessMask=VK_ACCESS_SHADER_WRITE_BIT;barrier.dstAccessMask=VK_ACCESS_HOST_READ_BIT|VK_ACCESS_SHADER_READ_BIT;'),
            ('vkCmdDispatch(command, groups, 1, 1);','if(groups==UINT32_MAX)vkCmdDispatchIndirect(command,args,12);else vkCmdDispatch(command,groups,1,1);')
        ]:
            assert harness.count(old)==1,old
            harness=harness.replace(old,new)
        (d/'harness.inc').write_text(harness)
        s=(T/'gpu_occlusion_group_stats.cpp').read_text();s=s[s.index('struct Pyramid {'):s.index('using U4=')]
        (d/'image.inc').write_text(s.replace('up.dstBinding=6;', 'up.dstBinding=8;').replace('values.push_back(v);','values.push_back(kind==5?(x<W/2?0.f:.9f):v);'))
        args=[os.environ.get('DXC','dxc'),'-Ges','-WX','-E','main','-I',SH,'-O3']
        regs='b0 t0 t4 t5 t8 u0 u1 u2 t9 u3 t1 t2 t3 t6 t7 t10 u4'.split()
        binds=[v for i,r in enumerate(regs) for v in ['-fvk-bind-register',r,'0',str(i),'0']]
        for tag,src in [('args','BuildMeshletCullDispatchCS.hlsl'),('cull','MeshletCullingCS.hlsl'),('mesh','BuildMeshDispatchCS.hlsl')]:
            for profile in ['cs_6_0','cs_6_5']:
                run(*args,'-T',profile,SH/src,'-Fo',tag+'.dxil')
            run(*args,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,SH/src,'-Fo',tag+'.spv')
        run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.environ.get('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+td,
            T/'meshlet_indirect_dispatch_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')
if __name__=='__main__':main()
