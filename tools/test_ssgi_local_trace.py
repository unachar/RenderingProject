"""Compile the production local binner + SSGI and compare against the split GPU workflow.
DXC, VULKAN_INCLUDE and VK_DRIVER_FILES select a local toolchain. SSGI_LOCAL_BENCH=1
measures alternating software Vulkan pairs on one submission, not native GPU frame time.
"""
import os
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path
import test_ssgi_facing_bound as common

ROOT=common.ROOT; SHADERS=ROOT/'shader/hlsl'

def verify_host():
    s=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
    assert 'if (g_TiledRayOrder && g_SsgiDirectPso)\n    {\n        if (!LoadPipeline(L"shader/hlsl/build/SsgiLocalTraceCS.cso", g_LocalTracePso, true)' in s
    assert 'g_LocalTracePso.Reset();' in s[s.index('void ScreenSpaceEffects::Shutdown'):s.index('bool ScreenSpaceEffects::Resize')]
    allocation=s[s.index('    const UINT rayCount ='):s.index('bool ScreenSpaceEffects::IsAvailable')]
    assert 'if (!g_LocalTracePso &&\n        FAILED(g_Device->CreateCommittedResource' in allocation
    assert allocation.index('g_RayOrder.Reset();') < allocation.index('!g_LocalTracePso')
    for create in ['CreateShaderResourceView','CreateUnorderedAccessView']:
        assert f'{create}(g_RayOrder.Get()' in allocation
    record=s[s.index('        D3D12_RESOURCE_STATES previousState;',s.index('void ScreenSpaceEffects::Execute')):]
    split,trace=record.split('        const auto giUav =',1)
    assert 'if (!g_LocalTracePso)' in split and split.count('commandList->Dispatch(')==1
    assert split.count('Transition(commandList, g_RayOrder.Get()')==2 and 'g_RayOrderInitialized = true;' in split
    assert 'constants.FeatureFlags.x ? g_LocalTracePso.Get() : g_IdentityTracePso.Get()' in trace
    assert 'commandList->Dispatch(g_RayGroups.X, g_RayGroups.Y, 1)' in trace
    for proj in ('DirectX12.vcxproj','DirectX12.vcxproj.filters'):
        assert any(el.get('Include','').endswith('SsgiLocalTraceCS.hlsl') for el in ET.parse(ROOT/proj).findall('.//{*}DxcShader'))

def main():
    verify_host()
    dxc=os.environ.get('DXC','dxc');sort=(SHADERS/'RayBinningCS.hlsl').read_text()
    trace=(SHADERS/'SsgiDeinterleavedCS.hlsl').read_text();fused=(SHADERS/'SsgiLocalTraceCS.hlsl').read_text()
    with tempfile.TemporaryDirectory(prefix='ssgi-local-') as tmp:
        wd=Path(tmp)
        def run(*args):subprocess.run(list(map(str,args)),cwd=wd,check=True)
        cpp=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
        sel=cpp[cpp.index('    if (g_TiledRayOrder && g_SsgiDirectPso)'):].split('    // Older installations',1)[0]
        cmd=cpp[cpp.index('        D3D12_RESOURCE_STATES previousState;',cpp.index('void ScreenSpaceEffects::Execute')):].split('\n    }\n\n    Transition(commandList, depth',1)[0]
        rec=(ROOT/'tools/ssgi_local_trace_recorder.cpp.in').read_text().replace('@SELECT@',sel).replace('@COMMANDS@',cmd)
        (wd/'host.cpp').write_text(rec)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','host.cpp','-o','host')
        run(wd/'host')
        options=['-O3','-WX','-Ges','-HV','2021']
        for profile in ('cs_6_0','cs_6_6'):
            run(dxc,*options,'-T',profile,'-E','main',SHADERS/'SsgiLocalTraceCS.hlsl','-Fo','local.dxil','-Fc','local.asm')
            asm=(wd/'local.asm').read_text()
            assert len(re.findall(r'call void @dx.op.barrier',asm))==4
            assert 'RayOrder' not in asm[asm.index('; Resource Bindings:'):asm.index('target datalayout')]
            assert len(re.findall('= atomicrmw add i32 addrspace',asm))==1
            run(dxc,*options,'-T',profile,'-E','main',SHADERS/'SsgiIdentityTraceCS.hlsl','-Fo','id.dxil','-Fc','id.asm')
            identityAsm=(wd/'id.asm').read_text()
            assert '@dx.op.barrier' not in identityAsm and 'addrspace(3) global' not in identityAsm
        def spv(body,bind,name):
            (wd/'probe.hlsl').write_text(body)
            bindings=[item for reg,i in bind for item in ('-fvk-bind-register',reg,'0',str(i),'0')]
            run(dxc,*options,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-E','main',
                '-I',SHADERS,*bindings,'probe.hlsl','-Fo',name+'.spv')
        bbind=[('b0',0),('t0',1),('t1',2),('u0',4),('u1',6)]
        binds=[(r,i) for i,r in enumerate(['b0','t0','t1','t2','t3','u0','u1','s0'])]
        spv(sort,bbind,'bin')
        observed='RWStructuredBuffer<uint> Keys:register(u1);\n'
        spv(observed+common.once(sort,'    RayOrder[tileIndex * 64u + destination] =',
            '    Keys[tileIndex*64+lane]=valid ? bin : 0xffffffffu;\n    RayOrder[tileIndex * 64u + destination] ='),bbind,'bins')
        spv(common.fixture(trace,False,True),binds,'trace')
        prod=fused.replace('#include "SsgiDeinterleavedCS.hlsl"',trace)
        spv(common.fixture(prod,False,False),binds,'fused')
        spv(common.fixture('#define RP_SSGI_IDENTITY_ORDER 1\n'+prod,False,False),binds,'identity')
        key='    if (sourceLane == 0xffffffffu)'
        seen=observed+common.once(prod,key,'        Keys[(group.y*((FullExtent.x+7)/8)+group.x)*64+lane]=sourceLane;\n'+key)
        spv(common.fixture(seen,False,False),binds,'lanes')
        common.prepare_harness(wd)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+tmp,
            ROOT/'tools/ssgi_local_trace_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':main()
