"""DXIL atomic/storage and real Vulkan RayOrder -> SSGI tests. Supply RAY_BIN_REFERENCE for historical A/B."""
import os
import re
import subprocess
import tempfile
from pathlib import Path
import test_ssgi_facing_bound as common

ROOT = common.ROOT
SHADERS = ROOT/'shader/hlsl'


def main():
    dxc = os.getenv('DXC','dxc')
    prod = (SHADERS/'RayBinningCS.hlsl').read_text(encoding='utf-8-sig')
    trace = (SHADERS/'SsgiDeinterleavedCS.hlsl').read_text(encoding='utf-8-sig')
    hist = os.getenv('RAY_BIN_REFERENCE')
    with tempfile.TemporaryDirectory(prefix='ssgi-ray-rank-') as t:
        wd = Path(t)
        def run(*args):
            subprocess.run(list(map(str,args)), cwd=wd, check=True)
        def compile_spv(body,entry,bind,name):
            (wd/'probe.hlsl').write_text(body,encoding='utf-8')
            bindings=[item for reg,i in bind for item in ('-fvk-bind-register',reg,'0',str(i),'0')]
            run(dxc,'-O3','-WX','-Ges','-HV','2021','-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2',
                '-fvk-use-dx-layout','-E',entry,*bindings,'probe.hlsl','-Fo',name+'.spv')
        for tag,body in (('now',prod),('old',Path(hist).read_text(encoding='utf-8-sig') if hist else prod)):
            for tiled in range(3):
                entry='main2D' if tiled else 'main'
                source=('#define RP_TILED_DISPATCH 1\n' if tiled else '')+body
                # Linux DXC may predate GetGroupWaveIndex. Exercise the same wave-prefix/fallback
                # bodies using the conventional linear subgroup mapping as a surrogate.
                if tiled == 2:
                    source='#define USE_SM610 1\n'+source.replace('GetGroupWaveIndex()', '(lane/WaveGetLaneCount())')
                (wd/'ray.hlsl').write_text(source,encoding='utf-8')
                for model in ('cs_6_0','cs_6_6'):
                    run(dxc,'-O3','-WX','-Ges','-HV','2021','-T',model,'-E',entry,'ray.hlsl','-Fo','test.dxil','-Fc','test.asm')
                    asm=(wd/'test.asm').read_text(encoding='utf-8')
                    old=(tag=='old' and hist)
                    assert len(re.findall('= atomicrmw add i32 addrspace',asm))==(3 if old else 1)
                    assert len(re.findall('call void @dx.op.barrier',asm))==3
                    words=sum(int(n or 1) for n in re.findall(r'addrspace\(3\) global (?:\[(\d+) x i32\]|i32), align 4',asm))
                    assert words==(114 if old else 32)
                # Some cross compilers predate 6.10. Compile the actual path when explicitly available.
                if tiled != 2 and os.getenv('RAY_BIN_DXC_610'):
                    run(os.environ['RAY_BIN_DXC_610'],'-O3','-WX','-HV','2021','-T','cs_6_10','-DUSE_SM610=1',
                        '-E',entry,'ray.hlsl','-Fo','sm610.dxil')
                keyout='RayOrder[tileIndex * 64u + destination] ='
                assert source.count(keyout)==1
                counted='RWStructuredBuffer<uint> SeenBins:register(u1);\n'+source.replace(keyout,
                    'SeenBins[tileIndex*64+lane]=valid ? bin : 0xffffffffu;\n    '+keyout)
                bind=[('b0',0),('t0',1),('t1',2),('u0',4),('u1',6)]
                compile_spv(counted,entry,bind,tag+str(int(tiled)))
                if tiled == 1:
                    compile_spv(source,entry,bind,tag+'bench')
        for direct in (False,True):
            compile_spv(common.fixture(trace,False,direct),'main',
                [(r,i) for i,r in enumerate(['b0','t0','t1','t2','t3','u0','u1','s0'])], 'trace'+str(int(direct)))
        common.prepare_harness(wd)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+t,
            ROOT/'tools/ssgi_ray_bin_rank_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')


if __name__=='__main__':
    main()
