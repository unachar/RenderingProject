"""Differential GPU test for small and full-size virtual geometry bin prefix tables.
Vulkan CPU ICD and DXC required. Optional DXC_SM610 compiles the newer engine
permutation; VG_PREFIX_BENCH=1 times genuine batches without instrumentation.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

TOOLS = Path(__file__).resolve().parent
ROOT = TOOLS.parent
SHADERS = ROOT/'shader/hlsl'

def main():
    shader=SHADERS/'VirtualGeometryBinningCS.hlsl'
    src=shader.read_text(encoding='utf-8-sig')
    prior=(src[:src.index('#define PREFIX_THREADS')]+(TOOLS/'vg_prefix_small_legacy.hlsli').read_text()
           +src[src.index('[numthreads(64, 1, 1)] void Scatter'):])
    dxc=os.getenv('DXC','dxc')
    with tempfile.TemporaryDirectory(prefix='vg-prefix-small-') as td:
        wd=Path(td)
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'harness.inc').write_text(h.replace('class Harness {','struct Harness {'))
        (wd/'old.hlsl').write_text(prior)
        args=['-I',SHADERS,'-Ges','-WX','-O3']
        regs='b0 t2 u0 u2 u3 t0 t1 u1'.split()
        binds=[a for i,r in enumerate(regs) for a in ['-fvk-bind-register',r,'0',str(i),'0']]
        def run(*args,env=None):subprocess.run(args,check=True,cwd=wd,env=env)
        for tag,srcfile in [('original',wd/'old.hlsl'),('new',shader)]:
            for spec in [False,True]:
                flags=['-DVG_SPECIALIZED_BINNING=1'] if spec else []
                for sm,compiler in [('cs_6_5',dxc),('cs_6_6',dxc),('cs_6_10',os.getenv('DXC_SM610'))]:
                    if not compiler:continue
                    extra=['-DUSE_SM610=1'] if sm=='cs_6_10' else []
                    run(compiler,*args,*flags,*extra,'-E','Prefix','-T',sm,srcfile,'-Fo','prefix.dxil','-Fc','prefix.ll')
                    ll=(wd/'prefix.ll').read_text()
                    assert len(re.findall(r'call void @dx.op.barrier\(i32 80, i32 9\)',ll))==(6 if tag=='original' else 4)
                run(dxc,*args,*flags,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,
                    '-T','cs_6_5','-E','Prefix',srcfile,'-Fo',tag+str(int(spec))+'.spv')
                if os.getenv('DXC_SM610'):
                    run(os.environ['DXC_SM610'],*args,*flags,'-DUSE_SM610=1','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,
                        '-T','cs_6_10','-E','Prefix',srcfile,'-Fo','sm610'+tag+str(int(spec))+'.spv')
        for entry in ['Reset','ResetIndirect','Count','Scatter']:
            run(dxc,*args,'-E',entry,'-T','cs_6_5',shader,'-Fo','entry.dxil')
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'-I'+td,TOOLS/'vg_prefix_small_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')
        if os.getenv('DXC_SM610'):
            run('./test','sm610',env={k:v for k,v in os.environ.items() if k!='VG_PREFIX_BENCH'})


if __name__=='__main__':main()
