"""Compare actual geometry preparation and typed SSGI against direct GBuffer inputs.
DXC, VULKAN_INCLUDE, VK_DRIVER_FILES select tools; SSGI_SOURCE_BENCH=1 times software Vulkan.
"""
import os
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1];SRC=ROOT/'shader/hlsl';TOOLS=ROOT/'tools'

def production_geometry_formats():
    # Follow the actual SSGI call -> descriptor slot -> resource constructor.
    # The typeless main DSV goes into a different COM pointer.
    engine=ROOT/'source/rendering'
    caller=(engine/'postprocesspass.cpp').read_text()
    call=caller.split('ScreenSpaceEffects::Execute(',1)[1].split(');',1)[0]
    pattern=r'm_GBuffer(Targets|SrvHandles)\[static_cast<UINT>\(GBufferType::(\w+)\)\]'
    routed=re.findall(pattern,call)
    assert routed==[('Targets','DEPTH'),('Targets','NORMAL'),('SrvHandles','DEPTH'),('SrvHandles','NORMAL')]
    create=(engine/'rendertargets.cpp').read_text()
    body=' '.join(create.split('UINT gbufferWidth = m_SceneWidth;',1)[1].split('ScreenSpaceEffects::Resize(',1)[0].split())
    for expr in ['UINT gbufferHeight = m_SceneHeight;',
                 'CD3DX12_RESOURCE_DESC::Tex2D(m_kDeferredRtvFormats[i], targetWidth, targetHeight, 1, 1, 1, 0, gbufferFlags)',
                 'IID_PPV_ARGS(&m_GBufferTargets[i])','gbufferSrvDesc.Format = m_kDeferredRtvFormats[i];',
                 'gbufferSrvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;', 'gbufferSrvDesc.Texture2D.MipLevels = 1;',
                 'CreateShaderResourceView(m_GBufferTargets[i].Get(), &gbufferSrvDesc, gbufferSrvCpuHandle)',
                 'g_kGBUFFER_SRV_START_INDEX + i','(cbvHeapCpuStart, gbufferSrvIndex, cbvIncrement)',
                 'm_GBufferSrvHandles[i] = CD3DX12_GPU_DESCRIPTOR_HANDLE(cbvHeapGpuStart, gbufferSrvIndex, cbvIncrement)']:
        assert expr in body,expr
    assert 'ScreenSpaceEffects::Resize(m_SceneWidth, m_SceneHeight, m_SceneColorFormat)' in create
    main_depth=(engine/'renderconfiguration.cpp').read_text()
    assert 'depthDesc.Format = DXGI_FORMAT_R32_TYPELESS;' in main_depth and 'IID_PPV_ARGS(&m_DepthStencilBuffer)' in main_depth
    enums=(engine/'rendertypes.h').read_text().split('enum class GBufferType',1)[1].split('{',1)[1].split('}',1)[0]
    names=[x.split('=')[0].strip() for x in enums.split(',')]
    table=(engine/'rendererstate.h').read_text().split('m_kDeferredRtvFormats[g_kGBUFFER_COUNT] = {',1)[1].split('}',1)[0]
    formats=re.findall(r'DXGI_FORMAT_\w+',table)
    actual=[formats[names.index(name)] for _,name in routed[:2]]
    assert actual==['DXGI_FORMAT_R32_FLOAT','DXGI_FORMAT_R16G16B16A16_FLOAT']
    return actual

def main():
    depth_format,normal_format=production_geometry_formats()
    dxc=os.getenv('DXC','dxc')
    s=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
    for name in ['SsgiSourceLocalCS','SsgiSourceIdentityCS']:
        assert f'LoadPipeline(L"shader/hlsl/build/{name}.cso"' in s
        for proj in ('DirectX12.vcxproj','DirectX12.vcxproj.filters'):
            assert any(el.get('Include','').endswith(name+'.hlsl') for el in ET.parse(ROOT/proj).findall('.//{*}DxcShader'))
    with tempfile.TemporaryDirectory(prefix='ssgi-geometry-') as tmp:
        wd=Path(tmp)
        def run(*args):subprocess.run(list(map(str,args)),cwd=wd,check=True)
        sel=s[s.index('    if (g_LocalTracePso &&'):s.index('    // Older installations can lack either shader.')]
        desc=s[s.index('static bool MatchesSsgiGeometryView'):s.index('static bool SsgiHasOnlyBlackOutput')]
        cmd=s[s.index('    const bool directSources ='):s.index('    else if (runGi && !clearGi)')]
        host=(TOOLS/'ssgi_source_geometry_recorder.cpp.in').read_text().replace('@SELECT@',sel).replace('@DESC@',desc).replace('@COMMANDS@',cmd)
        host=host.replace('@DEPTH_RESOURCE_FORMAT@',depth_format).replace('@NORMAL_RESOURCE_FORMAT@',normal_format)
        (wd/'host.cpp').write_text(host)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','host.cpp','-o','host')
        run(wd/'host')
        geom=(SRC/'ScreenSpaceGeometryCS.hlsl').read_text().replace('#include "ScreenSpaceDeinterleaveCS.hlsl"',(SRC/'ScreenSpaceDeinterleaveCS.hlsl').read_text())
        for fmt in ('rgba8','rgba16f'):
            for tag,name in [('geom','ScreenSpaceGeometryCS'),('lid','SsgiIdentityTraceCS'),('lbin','SsgiLocalTraceCS'),
                             ('sid','SsgiSourceIdentityCS'),('sbin','SsgiSourceLocalCS')]:
                source=SRC/(name+'.hlsl')
                body=source.read_text()
                for header in ('SsgiIdentityTraceCS','SsgiLocalTraceCS','SsgiDeinterleavedCS'):
                    body=body.replace(f'#include "{header}.hlsl"',(SRC/(header+'.hlsl')).read_text())
                if tag=='geom':
                    body=geom.replace('RWTexture2DArray<float> OutDepth','[[vk::image_format("r32f")]] RWTexture2DArray<float> OutDepth').replace('RWTexture2DArray<float4> OutNormal','[[vk::image_format("rgba16f")]] RWTexture2DArray<float4> OutNormal')
                else:body=body.replace('RWTexture2D<float4> OutIndirect',f'[[vk::image_format("{fmt}")]] RWTexture2D<float4> OutIndirect')
                opts=['-WX','-Ges','-HV','2021','-O3','-E','main']
                if fmt=='rgba8':
                    for profile in ('cs_6_0','cs_6_6'):
                        run(dxc,*opts,'-T',profile,source,'-Fo','native.dxil','-Fc','native.ll')
                        asm=(wd/'native.ll').read_text();resources=asm[asm.index('; Resource Bindings:'):asm.index('target datalayout')]
                        if tag in ('sid','sbin'):assert all(x in resources for x in ['SsgiFullDepth','SsgiFullNormal']) and 'DeinterleavedDepth' not in resources
                (wd/'probe.hlsl').write_text(body)
                run(dxc,*opts,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-fvk-t-shift',1,0,'-fvk-u-shift',4,0,
                    '-I',SRC,'probe.hlsl','-Fo',f'{tag}-{fmt}.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),(' : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', ' : (binding<4?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),4},{Kind(1),12},{Kind(4),12}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),
                    ('dp.maxSets = 1;','dp.maxSets = 4;'),('desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT','desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT'),
                    ('d.pNext = &scalar;', 'features.features.shaderStorageImageExtendedFormats=VK_TRUE; d.pEnabledFeatures=&features.features; d.pNext=&scalar;')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        typed=(TOOLS/'ssgi_light_history_vulkan.cpp').read_text().split('struct Audit{')[0]
        (wd/'typed_images.inc').write_text(typed)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+tmp,'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),TOOLS/'ssgi_source_geometry_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':main()
