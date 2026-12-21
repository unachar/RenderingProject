"""Compare the real SSGI trace and layered resolve with a typed opaque-black clear.
DXC, VULKAN_INCLUDE and VK_DRIVER_FILES select a local toolchain; CPU Vulkan, not RTX timing.
"""
import os
from pathlib import Path
import subprocess
import tempfile
ROOT=Path(__file__).resolve().parents[1]
TOOLS=ROOT/'tools';HLSL=ROOT/'shader/hlsl'

def main():
    with tempfile.TemporaryDirectory(prefix='ssgi-clear-') as tmp:
        wd=Path(tmp)
        def run(*args):subprocess.run(list(map(str,args)),cwd=wd,check=True)
        s=(ROOT/'source/rendering/screenspaceeffects.cpp').read_text()
        start=s.index('static bool SsgiHasOnlyBlackOutput');end=s.index('void ScreenSpaceEffects::Execute(',start)
        sl=s.index('    const bool runAo',end);ep=s.index('    frameIndex %=',sl)
        host=(TOOLS/'ssgi_black_clear_bindings.cpp.in').read_text().replace('@CLEAR@',s[start:end]).replace('@CHOOSE@',s[sl:ep])
        assert 'if (runAo)' in s[ep:] and 'if (runGi && !clearGi)' in s[ep:]
        assert 'clearHeap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;' in s
        store=s[s.index('    g_Device->CreateUnorderedAccessView(resource.Get()'):s.index('void BindCommon(')]
        assert store.count('CreateUnorderedAccessView(resource.Get(), nullptr, &uav,')==2
        assert 'uavIndex == RendererState::g_kSSGI_UAV_INDEX' in store and 'GetCPUDescriptorHandleForHeapStart' in store
        assert 'g_GiClearHeap.Reset();' in s[s.index('void ScreenSpaceEffects::Shutdown'):s.index('bool ScreenSpaceEffects::Resize')]
        cap=s[s.index('void ScreenSpaceEffects::CaptureHistory'):s.index('D3D12_GPU_DESCRIPTOR_HANDLE ScreenSpaceEffects::GetAoSrv')]
        assert 'GetSsgiIntensity' not in cap and 'GetSsgiEnabled()' in cap and 'g_HistoryValid = true;' in cap
        (wd/'host.cpp').write_text(host)
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','host.cpp','-o','host')
        run(wd/'host')
        for fmt in ('rgba8','rgba16f'):
            for tag in ('direct','array','resolve'):
                path=HLSL/('SsgiResolveCS.hlsl' if tag=='resolve' else 'SsgiDeinterleavedCS.hlsl')
                text=('#define RP_SSGI_DIRECT 1\n' if tag=='direct' else '')+path.read_text()
                text=text.replace('RWTexture2D<float4>',f'[[vk::image_format("{fmt}")]] RWTexture2D<float4>').replace(
                    'RWTexture2DArray<float4>',f'[[vk::image_format("{fmt}")]] RWTexture2DArray<float4>')
                (wd/'test.hlsl').write_text(text)
                run(os.getenv('DXC','dxc'),'-O3','-WX','-Ges','-T','cs_6_0','-HV','2021','-E','main','-spirv',
                    '-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-fvk-t-shift',1,0,'-fvk-u-shift',5,0,
                    '-fvk-s-shift',6,0,'test.hlsl','-Fo',tag+'-'+fmt+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('LayoutBinding, 7>','LayoutBinding, 6>'),
           (' : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',' : (binding<4?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:(binding==4?VK_DESCRIPTOR_TYPE_STORAGE_BUFFER:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE));'),
           ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),3},{Kind(1),9},{Kind(4),3},{Kind(5),3}}'),
           ('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;'),('dp.maxSets = 1;','dp.maxSets = 3;'),
           ('desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT','desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT'),
           ('d.pNext = &scalar;','features.features.shaderStorageImageExtendedFormats = VK_TRUE; d.pEnabledFeatures = &features.features; d.pNext = &scalar;')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        # Reuse the exact optimal-tiled image/submit helpers from the SSGI capture A/B.
        base=(TOOLS/'ssgi_light_history_vulkan.cpp').read_text()
        (wd/'ssgi_images.inc').write_text(base[:base.index('struct Audit{')])
        run(os.getenv('CXX','c++'),'-std=c++17','-Wall','-Wextra','-Werror','-O2','-I'+tmp,
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),TOOLS/'ssgi_black_clear_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':main()
