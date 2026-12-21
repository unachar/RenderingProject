"""Real NRD compose DXIL + R32 guide/RG16F visibility image differential (software Vulkan).
Requires official NRD 4.17.3 configured headers (NRD_SDK or External/NRD/sdk).
DXC/VULKAN_INCLUDE/VK_ICD_FILENAMES may select the cloud toolchain. Does not run NRD itself.
"""
from pathlib import Path
import os
import re
import shutil
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
TOOLS=ROOT/'tools'
HLSL=ROOT/'shader/hlsl'

def value_graph(text,key):
    # Expand the DXIL SSA that generated a float. ID numbers and commutative operand
    # ordering can differ between kernels; precision flags, constants and resource registers cannot.
    nodes=dict(re.findall(r'^  (%\d+) = (.*?)(?:  ;.*)?$',text,re.M))
    def expand(node):
        row=re.sub(r'!dx.precise !\d+', '!dx.precise', nodes[node])
        if row.startswith('call %dx.types.Handle @dx.op.createHandle'):
            return re.sub(r'^.*i8 (\d+), i32 \d+, i32 (\d+), i1 false\)$',r'resource(\1,\2)',row)
        comm=re.fullmatch(r'(f(?:mul|add)(?: fast)? float) (%\d+), (%\d+)',row)
        if comm:return comm[1]+' '+','.join(sorted((expand(comm[2]),expand(comm[3]))))
        return re.sub(r'%\d+\b',lambda m:'('+expand(m[0])+')',row)
    return expand(key)

def test_viewz():
    sdk=Path(os.getenv('NRD_SDK', ROOT/'External/NRD/sdk'))
    cpp=(ROOT/'source/rendering/raytracing.cpp').read_text()
    full=(HLSL/'RaytracingCS.hlsl').read_text()
    predicate=re.search(r'const bool composeFromViewZ =\s*(.*?);',cpp,re.S)[1]
    assert 'Guides[2].Get(), kComputeRead' in cpp
    assert cpp.count('SetComputeRootDescriptorTable(1, depthSrv);')==1
    assert cpp.count('composeFromViewZ ? Gpu(kComposeViewZSrvStart + g_FrameIndex)')==1
    assert 'CreateShaderResourceView(slotGuide.Get(), &srv, Cpu(kComposeViewZSrvStart + g_FrameIndex));' in cpp
    assert 'slotGuide == g_SharedGuides[index]' in cpp and 'DXGI_FORMAT_R32_FLOAT' in cpp
    assert 'externalInputs[i].State' in (ROOT/'source/rendering/nrddenoiser.cpp').read_text()
    # Compare the shipping shader to the same shader without just the guide fast path.
    guard=re.search(r'    \[branch\] if \(\(Features.z & 4u\) != 0u\).*?\n    }\n',full,re.S)[0]
    assert full.count(guard)==1
    cb=full[full.index('cbuffer RaytracingConstants'):full.index('#include "../../source/rendering/stablesampling.h"')]
    geom=full[full.index('    float2 uv ='):full.index('    bool withinDenoiseRange')]
    sky=re.search(r'NrdViewZ\[pixel\] = ([0-9.]+f);',full)[1]
    assert 'NrdViewZ[pixel] = viewZ;' in full and 'const float viewZ = viewZValue;' in full
    trace=cb+'''
Texture2D<float> Depth:register(t1);
[[vk::image_format("r32f")]] RWTexture2D<float> ViewZ:register(u0);
[numthreads(8,8,1)] void Guide(uint3 id:SV_DispatchThreadID){
    uint2 pixel=id.xy;if(any(pixel>=ExtentSamples.xy))return;
    float depth=Depth.Load(int3(pixel,0));
    if(depth<=0.0f){ViewZ[pixel]=SKY;return;}
GEOM
    ViewZ[pixel]=viewZValue;
}'''.replace('SKY',sky).replace('GEOM',geom)
    with tempfile.TemporaryDirectory(prefix='rp-nrd-guide-') as td:
        wd=Path(td)
        # Leave the engine checkout and SDK unchanged. Include only real configured SDK headers.
        inc=wd/'layout/shader/hlsl';inc.mkdir(parents=True)
        sdkInc=wd/'layout/External/NRD/sdk/Shaders';sdkInc.mkdir(parents=True)
        for f in ('NRD.hlsli','NRDConfig.hlsli'):shutil.copyfile(sdk/'Shaders'/f,sdkInc/f)
        def run(*cmd):subprocess.run(list(map(str,cmd)),cwd=wd,env={**os.environ,'XDG_CACHE_HOME':str(wd/'cache')},check=True)
        dxc=os.getenv('DXC','dxc')
        src=wd/'kernel.hlsl'
        flags=['-Ges','-WX','-O3','-T','cs_6_5','-HV','2021','-DUSE_NRD=1','-I',inc,'-I',HLSL]
        spirv=['-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout']
        for k,n in [('b0',0),('t1',1),('t5',2),('t6',3),('u0',4)]:spirv+=['-fvk-bind-register',k,'0',str(n),'0']
        for mode,prec in [('prod',[]),('strict',['-Gis'])]:
            for variant,body in [('old',full.replace(guard,'')),('new',full)]:
                src.write_text(body)
                for entry in ('main','ComposeShadow','ComposeAmbient','ComposeVisibility'):
                    tag=mode+variant+entry
                    run(dxc,*flags,*prec,'-E',entry,src,'-Fo',tag+'.dxil','-Fc',tag+'.ll')
                    if entry=='main':continue
                    dxil=(wd/(tag+'.ll')).read_text()
                    assert dxil.count('call %dx.types.ResRet.f32 @dx.op.textureLoad')==3,tag
                    assert dxil.count('call void @dx.op.textureStore')==1,tag
                    if variant=='new':
                        block=dxil.split('!dx.controlflow.hints')[1].split('br label')[0]
                        assert 'fcmp' in block and 'fdiv' not in block and 'FMad' not in block,tag
                main_ll=(wd/(mode+variant+'main.ll')).read_text()
                stores=re.findall(r'^  call void @dx.op.textureStore.*?float (%\d+),',main_ll,re.M)
                zkeys=[k for k in stores if re.search(r'^  '+k+r' =.*?; FAbs\(value\)',main_ll,re.M)]
                assert len(zkeys)==1
                oracle=value_graph(main_ll,zkeys[0])
                for entry in ('ComposeShadow','ComposeAmbient','ComposeVisibility'):
                    ll=(wd/(mode+variant+entry+'.ll')).read_text()
                    comparisons=re.findall(r'fcmp (?:fast )?olt float (%\d+),',ll)
                    assert any(oracle==value_graph(ll,key) for key in comparisons),(mode,variant,entry)
                # Software Vulkan has no ray-query pipeline. Compile the unchanged compose entry
                # bodies and official NRD functions without the unrelated DXR trace declarations.
                compose=cb+'#include "../../External/NRD/sdk/Shaders/NRD.hlsli"\n'+'''Texture2D<float> Depth:register(t1);
Texture2D<float> DenoisedShadow:register(t5);
Texture2D<float> DenoisedAmbient:register(t6);
[[vk::image_format("rg16f")]] RWTexture2D<float2> Visibility:register(u0);
'''+body[body.index('bool InDenoiseRange('):].rsplit('#endif',1)[0]
                src.write_text(compose)
                for entry in ('ComposeShadow','ComposeAmbient','ComposeVisibility'):
                    run(dxc,*flags,*prec,*spirv,'-E',entry,src,'-Fo',mode+variant+entry+'.spv')
            src.write_text(trace);run(dxc,*flags,*prec,*spirv,'-E','Guide',src,'-Fo',mode+'guide.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [('class Harness {','struct Harness {'),
                    (' : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', ' : (binding<4?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_IMAGE);'),
                    ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),3},{Kind(4),3}}'),
                    ('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;'),
                    ('desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT','desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT'),
                    ('d.pNext = &scalar;','features.features.shaderStorageImageExtendedFormats = VK_TRUE; d.pEnabledFeatures = &features.features; d.pNext = &scalar;')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        image=(TOOLS/'ssgi_light_history_vulkan.cpp').read_text();(wd/'image.inc').write_text(image[image.index('struct Image {'):image.index('struct Params {')])
        (wd/'range.inc').write_text('return '+predicate+';')
        run(os.getenv('CXX','c++'),'-O2','-std=c++20','-Wall','-Wextra','-Werror','-I'+td,'-I'+str(ROOT/'source'),
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),TOOLS/'nrd_compose_viewz_vulkan.cpp','-l:libvulkan.so.1','-o','run')
        run(wd/'run')
if __name__=='__main__':test_viewz()
