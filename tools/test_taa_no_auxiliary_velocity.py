"""Forward+ TAA: compile both PS profiles, verify the host-SRV contract, and render A/B images.
Set DXC / VULKAN_INCLUDE / VK_ICD_FILENAMES. Optional --bench adds pass timestamps, not engine frames.
"""
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'

def main():
    src=(SH/'TAA_BlendPS.hlsl').read_text()
    at=src.index('    float2 velocity = 0;')
    end=src.index('    const float2 historyUv',at)
    old=src[:at]+(TOOLS/'taa_geometry_neighborhood_reference.hlsli').read_text()+src[end:]
    host=(ROOT/'source/rendering/postprocesspass.cpp').read_text()
    targets=(ROOT/'source/rendering/rendertargets.cpp').read_text()
    assert re.search(r'CreateShaderResourceView\(nullptr, &nullAuxDesc,\s*CD3DX12_CPU_DESCRIPTOR_HANDLE\(cbvHeapCpuStart, RendererState::g_kVELOCITY_CALCULATION_SRV_INDEX',targets)
    flags=re.findall(r'(constants|cbData)\[20\] = deferred \? 1\.0f : -1\.0f;',host)
    assert flags==['constants','cbData']
    for v in flags:
        en=host.index(v+'[20] = deferred')
        region=host[host.rindex('const bool deferred =',0,en):en]
        assert 'm_RenderMode == RenderMode::DEFERRED' in region
        assert re.search(r'SetGraphicsRootDescriptorTable\(5, deferred\s*\? m_GBufferSrvHandles\[static_cast<UINT>\(GBufferType::VELOCITY\)\] : nullAux\)',region)
        assert 'g_kVELOCITY_CALCULATION_SRV_INDEX' in region
        assert f'SetGraphicsRoot32BitConstants(4, _countof({v}), {v}, 0)' in host[en:en+300]
    dxc=os.getenv('DXC','dxc')
    with tempfile.TemporaryDirectory(prefix='taa-motion-') as tmp:
        wd=Path(tmp)
        def run(*args):
            subprocess.run(list(map(str,args)),cwd=wd,check=True,env={**os.environ,'XDG_CACHE_HOME':tmp+'/cache'})
        for profile in ('ps_6_0','ps_6_5'):
            for mode in (None,-1,0,1):
                # Specialization is for checking resource requirements only; raster tests use
                # the uniform branch and switch its value between consecutive actual draws.
                text=src if mode is None else src.replace('float3 RgbToYCoCg(',f'#define TaaAuxMode ({mode}.0f)\nfloat3 RgbToYCoCg(')
                (wd/'check.hlsl').write_text(text)
                run(dxc,'-E','main','-T',profile,'-HV','2021','-WX','-Ges','-O3','-I',SH,'check.hlsl','-Fo','ps.dxil','-Fc','ps.ll')
                asm=(wd/'ps.ll').read_text()
                for aux in ('DepthBuffer','VelocityBuffer'):
                    assert bool(re.search('^; '+aux+r'\s+texture',asm,flags=re.M))==(mode!=-1)
        for tag,s in [('old',old),('new',src)]:
            for i,bind in enumerate(['cbuffer AaConstants','Texture2D<float4> CurrentColor','Texture2D<float4> HistoryColor',
                'Texture2D<float> DepthBuffer','Texture2D<float4> VelocityBuffer','Texture2D<float4> GBufferBaseColor','SamplerState LinearSampler']):
                assert s.count(bind)==1
                s=s.replace(bind,f'[[vk::binding({i})]] '+bind)
            (wd/'run.hlsl').write_text(s)
            run(dxc,'-E','main','-T','ps_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-I',SH,'-O3','-Ges','-WX','run.hlsl','-Fo',tag+'.spv')
        (wd/'vs.hlsl').write_text('struct V {float4 p:SV_POSITION; float2 uv:TEXCOORD0;}; V main(uint i:SV_VertexID){V o;o.uv=float2(i&1,(i>>1)&1)*2;o.p=float4(o.uv*float2(2,-2)+float2(-1,1),0,1);return o;}')
        run(dxc,'-E','main','-T','vs_6_0','-spirv','-fspv-target-env=vulkan1.2','-O3','-Ges','-WX','vs.hlsl','-Fo','vs.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),('VK_QUEUE_COMPUTE_BIT','VK_QUEUE_GRAPHICS_BIT'),
                    ('VK_SHADER_STAGE_COMPUTE_BIT, nullptr','VK_SHADER_STAGE_FRAGMENT_BIT, nullptr'),
                    ('binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER',
                     'binding==0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==6 ? VK_DESCRIPTOR_TYPE_SAMPLER : VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1}, {Kind(1),5}, {Kind(6),1}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        im=(TOOLS/'bloom_view_visibility_vulkan.cpp').read_text()
        im=im[im.index('using U ='):im.index('int main(')]
        (wd/'image.inc').write_text(im.replace('if(storage)ci.usage|=VK_IMAGE_USAGE_STORAGE_BIT;','if(storage)ci.usage|=VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;'))
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
            '-I'+str(ROOT/'source'),'-I'+tmp,TOOLS/'taa_no_aux_graphics_vulkan.cpp','-l:libvulkan.so.1','-o','verify')
        run(wd/'verify')
        if '--bench' in sys.argv:run(wd/'verify','bench',os.getenv('TAA_BENCH_WIDTH','641'))
if __name__=='__main__':main()
