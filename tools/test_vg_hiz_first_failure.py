"""Run Partition/Retest end to end; compare visible/deferred record multisets, append tails, totals and taps.
The driver may broadcast the mip operand of GetDimensions between lanes. We therefore
also run an oracle copy with literal query/load mip operands for every selectable level.
Optional VG_HIZ_BENCH=1 times the ordinary, non-instrumented full entry.
"""
from pathlib import Path
import os
import subprocess
import tempfile

TOOLS=Path(__file__).resolve().parent
ROOT=TOOLS.parent
SH=ROOT/'shader/hlsl'
OLD='''        float farthest = 1.0f;
        for (uint y = first.y; y <= last.y; ++y)
        {
            for (uint x = first.x; x <= last.x; ++x)
            {
                float depth = HiZ.Load(int3(x, y, mip));
                if (!isfinite(depth)) return false;
                farthest = min(farthest, depth);
            }
        }
        return nearest < farthest - max(Bias, 0.0f);'''

def inject(src,entry,counted,literal):
    start=src.index('bool OcclusionCullCached(');end=src.index('bool ConeCullCached(',start)
    body=src[start:end]
    helpers='static uint taps=0u, queries=0u;\n'
    # The real textures (up to 513) need ten mip levels; fail-safe zero for a bad fixture.
    helpers+='void Dimensions(uint mip,out uint w,out uint h,out uint levels){\n'
    if counted:helpers+='++queries;'
    if literal:
        helpers+='switch(mip){'+''.join(f'case {m}:HiZ.GetDimensions({m},w,h,levels);break;\n' for m in range(10))+'default:w=h=levels=0;}}\n'
    else:helpers+='HiZ.GetDimensions(mip,w,h,levels);}\n'
    helpers+='float ReadTap(int3 p){'
    if counted:helpers+='++taps;'
    if literal:
        helpers+='switch(p.z){'+''.join(f'case {m}:return HiZ.Load(int3(p.xy,{m}));\n' for m in range(10))+'default:return 0;}}\n'
    else:helpers+='return HiZ.Load(p);}\n'
    body=body.replace('HiZ.GetDimensions(mip, width, height, mips);','Dimensions(mip, width, height, mips);').replace('HiZ.Load(','ReadTap(')
    src=src[:start]+helpers+body+src[end:]
    if counted:
        start=src.index('[numthreads(64, 1, 1)] void '+entry);end=src.index('\n}',start)
        src='RWStructuredBuffer<uint2> Work : register(u16);\n'+src[:end]+'\n    Work[id.x] = uint2(taps,queries);'+src[end:]
    return src

def main():
    shader=SH/'VirtualGeometryTraversalCS.hlsl';src=shader.read_text()
    a=src.index('        // The footprint now contains');b=src.index('\n    }',a)
    old=src[:a]+OLD+src[b:]
    with tempfile.TemporaryDirectory(prefix='vg-hiz-fail-') as tmp:
        wd=Path(tmp)
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('VkDescriptorSetLayoutBinding, 7','VkDescriptorSetLayoutBinding, 13'),
         ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;','VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==12?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
         ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),11},{Kind(12),1}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),
         ('VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;','VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;')]:
            assert h.count(a)==1;h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        s=(TOOLS/'gpu_occlusion_group_stats.cpp').read_text()
        (wd/'image.inc').write_text(s[s.index('struct Pyramid {'):s.index('using U4=')].replace('up.dstBinding=6;', 'up.dstBinding=12;'))
        args=[os.getenv('DXC','dxc'),'-I',SH,'-Ges','-WX','-O3']
        regs='b0 t0 t3 t8 u1 u2 u10 u11 u12 u13 u14 u16 t9 t1 t2 t4 t5 t6 t7 t10 t11 u0 u3 u4 u5 u6 u7 u8 u9 u15'.split()
        binds=[a for i,r in enumerate(regs) for a in ['-fvk-bind-register',r,'0',str(i),'0']]
        def run(*args,env=None):subprocess.run(args,check=True,cwd=wd,env=env)
        for model in ['cs_6_5','cs_6_6']:
            for ep in ['Traverse','Reset','BuildArguments','Partition','Retest','BuildTemporalArguments']:
                run(*args,'-T',model,'-E',ep,shader,'-Fo','production.dxil')
        for tag,text in [('old',old),('new',src)]:
            for ep in ['Partition','Retest']:
                for counted in [False,True]:
                    for literal in [False,True]:
                        (wd/'case.hlsl').write_text(inject(text,ep,counted,literal) if counted or literal else text)
                        filename=('literal' if literal else '')+tag+ep+('Count' if counted else '')+'.spv'
                        run(*args,'-T','cs_6_5','-E',ep,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,'case.hlsl','-Fo',filename)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'-I'+tmp,TOOLS/'vg_hiz_first_failure_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')
        run('./test','literal',env={k:v for k,v in os.environ.items() if k!='VG_HIZ_BENCH'})

if __name__=='__main__': main()
