"""Test legacy and capture-in-trace-layout SSGI history on real software Vulkan images.
SSGI_HISTORY_REFERENCE can point at the original ScreenSpaceDeinterleaveCS.hlsl;
SSGI_HISTORY_BENCH=1 adds paired copy+deinterleave vs capture+geometry dispatch timings.
DXC, VULKAN_INCLUDE and VK_DRIVER_FILES select a local toolchain. No native DX12/RTX timing.
"""
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / 'shader/hlsl'
TOOLS = ROOT/'tools'

def verify_host():
    cpp=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
    source=(ROOT/'source/rendering/postprocesspass.cpp').read_text()
    shader=(ROOT/'source/rendering/rendertargets.cpp').read_text()
    assert 'srvDesc.Format = m_SceneColorFormat;' in shader
    idx=source.index('ScreenSpaceEffects::CaptureHistory(')
    assert 'GetRenderTargetSrvHandle(RenderTargetType::Scene)' in source[idx:idx+260]
    assert source.index('ScenePasses::DrawForwardPlusTransparency();') < idx < source.index('AdvancedEffects::Execute(',idx)
    assert 'if (!g_LightHistoryPso)\n    {\n        auto historyDesc' in cpp
    assert 'g_Device->CreateShaderResourceView(g_History.Get(), &historySrv' in cpp
    for shader in ('ScreenSpaceGeometryCS','ScreenSpaceLightHistoryCS'):
        assert f'LoadPipeline(L"shader/hlsl/build/{shader}.cso"' in cpp
        for file in ('DirectX12.vcxproj','DirectX12.vcxproj.filters'):
            e=ET.parse(ROOT/file)
            assert len([s for s in e.findall('.//{*}DxcShader') if s.get('Include','').endswith(shader+'.hlsl')])==1
    cap=cpp[cpp.index('void ScreenSpaceEffects::CaptureHistory'):cpp.index('D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetAoSrv')]
    assert 'g_HistoryValid = false;' in cap[:cap.index('if (!commandList')]
    fast=cap[cap.index('if (g_LightHistoryPso)'):cap.index('if (!g_History)')]
    assert fast.count('Transition(commandList, lighting,')==fast.count('Transition(commandList, g_DeLight.Get(),')==2
    assert 'SetComputeRootDescriptorTable(0, lightingSrv)' in fast and 'SetComputeRootDescriptorTable(6, Gpu(RendererState::g_kSS_DEINTERLEAVED_LIGHT_UAV_INDEX))' in fast
    assert 'Dispatch((g_DeWidth + 7u) / 8u, (g_DeHeight + 7u) / 8u, 16)' in fast
    assert 'CopyResource' not in fast and 'CopyResource(g_History.Get(), lighting)' in cap[len(fast):]
    for block in ('bool ScreenSpaceEffects::Resize','void ScreenSpaceEffects::Shutdown'):
        sec=cpp[cpp.index(block):].split('\n}',1)[0]; assert 'g_HistoryValid = false;' in sec
    assert cpp.count('if (!keepCapturedLight)')==2


def verify_commands(wd,run):
    s=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
    body=(TOOLS/'ssgi_light_history_bindings.cpp.in').read_text()
    start=s.index('    if (!LoadPipeline(L"shader/hlsl/build/ScreenSpaceGeometryCS.cso"')
    select=s[start:s.index('    auto uploadHeap =',start)]
    start=s.index('void ScreenSpaceEffects::CaptureHistory')
    capture=s[start:s.index('D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetAoSrv()',start)]
    start=s.index('        Transition(commandList, g_DeDepth.Get()',s.index('void ScreenSpaceEffects::Execute('))
    prepare=s[start:s.index('        D3D12_RESOURCE_STATES previousState',start)]
    for key,val in [('@SELECT@',select),('@CAPTURE@',capture),('@PREPARE@',prepare)]:body=body.replace(key,val)
    (wd/'host.cpp').write_text(body)
    run(os.getenv('CXX','c++'),'-std=c++17','-Wall','-Wextra','-Werror','-O2','host.cpp','-o','host')
    run(wd/'host')

def main():
    verify_host()
    with tempfile.TemporaryDirectory(prefix='ssgi-history-') as tmp:
        wd=Path(tmp)
        def run(*args): subprocess.run(list(map(str,args)),cwd=wd,check=True)
        verify_commands(wd,run)
        dxc=os.getenv('DXC','dxc')
        src=HLSL/'ScreenSpaceDeinterleaveCS.hlsl'
        for fmt in ('rgba8','rgba16f'):
            sources={'reference':Path(os.getenv('SSGI_HISTORY_REFERENCE',src)).read_text(),'full':src.read_text(),
                 'geometry':(HLSL/'ScreenSpaceGeometryCS.hlsl').read_text().replace('#include "ScreenSpaceDeinterleaveCS.hlsl"',src.read_text()),
                 'capture':(HLSL/'ScreenSpaceLightHistoryCS.hlsl').read_text()}
            for tag,s in sources.items():
                out=wd/(tag+'.hlsl');out.write_text(s)
                args=[dxc,'-O3','-WX','-Ges','-HV','2021','-E','main']
                if fmt=='rgba8':
                    for profile in ('cs_6_0','cs_6_6'):
                        run(*args,'-T',profile,out,'-Fo',tag+'.dxil','-Fc',tag+'.ll')
                    if tag=='geometry':
                        ll=(wd/'geometry.ll').read_text()
                        for unused in ('OutLighting','PreviousLighting'):assert unused not in ll
                # DXIL typed UAV format comes from the view. Vulkan SPIR-V declares
                # that format in the image type itself; exercise the two engine formats.
                for ty,name,f in [('float','OutDepth','r32f'),('float4','OutNormal','rgba16f'),('float4','OutLighting',fmt)]:
                    orig=f'RWTexture2DArray<{ty}> {name}'
                    s=s.replace(orig,f'[[vk::image_format("{f}")]] '+orig)
                out.write_text(s)
                run(*args,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-fvk-t-shift',1,0,'-fvk-u-shift',4,0,out,'-Fo',tag+'-'+fmt+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),
            (' : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', ' : (binding<4?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);'),
            ('{{Kind(0), 1}, {Kind(1), 6}}', '{{Kind(0),4},{Kind(1),12},{Kind(4),12}}'),
            ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),('dp.maxSets = 1;', 'dp.maxSets = 4;'),
            ('desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT', 'desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT'),
            ('d.pNext = &scalar;', 'features.features.shaderStorageImageExtendedFormats = VK_TRUE; d.pEnabledFeatures = &features.features; d.pNext = &scalar;')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic','-I'+tmp,
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),TOOLS/'ssgi_light_history_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__': main()
