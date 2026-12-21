"""Check actual 8x8 compute-quads, HDR texture fetches and odd-edge helper lanes.
Use a Vulkan CPU ICD and headers with VK_KHR_compute_shader_derivatives.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

TOOLS=Path(__file__).resolve().parent
ROOT=TOOLS.parent
SHADERS=ROOT/'shader/hlsl'
SRC=SHADERS/'GPUDrivenDisplayDetailCS.hlsl'
OLD_BLOCK="""
bool BlockHasDetail(uint2 block,uint2 unused,uint2 displayExtent,uint2 internalExtent) {
 const float2 uv=(float2(block)+1.f)/float2(displayExtent);
 const int2 internalBase=(int2)floor(InternalPositionForDisplayUv(uv,internalExtent));
 const int2 lastInternal=int2(internalExtent)-1;
 const float exposure=DisplayDetailExposure();
 float lowest=1.f,highest=0.f;
 [unroll]for(uint i=0;i<4;++i){
    const int2 samplePixel=clamp(internalBase+int2(i&1u,i>>1u),0,lastInternal);
    const float3 display=DisplayApprox(SceneLighting.Load(int3(samplePixel,0)).rgb,exposure);
    const float luminance=dot(display,float3(.2126f,.7152f,.0722f));
    lowest=min(lowest,luminance); highest=max(highest,luminance);
 }
 return highest-lowest>=kMinimumDisplayContrast;
}"""
TAIL="""
[numthreads(8,8,1)]void main(uint3 thread:SV_DispatchThreadID){
 const uint2 pixel=min(thread.xy,extent-1u);
 const uint2 block=pixel&~1u;
 uint mask=mode<16?mode:((block.x*2909u+block.y*131u+seed)*2654435761u)>>28;
 uint2 off=thread.xy&1u;
 uint2 top=thread.xy&~1u;
 uint valid=0;
 [unroll] for(uint k=0;k<4;++k)if(all(top+uint2(k&1u,k>>1)<extent))valid|=1u<<k;
 // Model the unchanged upstream quad-uniform activation without evaluating
 // Mesa 25 lavapipe's unsupported fused integer quad-vote instruction.
 bool anyWeight=(valid&mask)!=0;
 bool detail=false;
 if(anyWeight)detail=BlockHasDetail(block,off,extent,internal);
 const uint index=thread.y*((extent.x+7)/8*8)+thread.x;
 // Force DerivativeGroupQuadsKHR rather than a driver's optional linear quad packing.
 Out[index]=uint4(anyWeight,detail,count,asuint(ddx(float(thread.x))));
}
"""


def function(s,key):
    a=s.index(key);return s[a:s.index('\n}',a)+2]


def main():
    s=SRC.read_text(encoding='utf-8-sig')
    common=(SHADERS/'DisplayDetailCommon.hlsli').read_text()
    head="""
cbuffer Params : register(b0){uint2 extent,internal;float4 DisplayDetailParams;uint mode,seed,unused0,unused1;};
Texture2D<float4> SceneLighting:register(t0); RWStructuredBuffer<uint4> Out:register(u0);
static uint count;
float4 ReadScene(int3 p){++count;return SceneLighting.Load(p);}
static const float kMinimumDisplayContrast=0.012f;
"""
    for key in ('float2 InternalPositionForDisplayUv','float3 DisplayApprox','float DisplayDetailExposure'):
        head+=function(common,key)+'\n'
    assert 'BlockHasDetail(pixel & ~1u, thread.xy & 1u, displayExtent, internalExtent)' in s
    with tempfile.TemporaryDirectory(prefix='display-quad-gate-') as temp:
        wd=Path(temp);dxc=os.getenv('DXC','dxc')
        def run(*args):subprocess.run(args,cwd=wd,check=True)
        for name,block in [('old',OLD_BLOCK),('new',function(s,'bool BlockHasDetail'))]:
            for count in (False,True):
                b=block.replace('SceneLighting.Load(', 'ReadScene(') if count else block
                f=name+('Count' if count else '')
                (wd/'gate.hlsl').write_text(head+b+'\n'+TAIL)
                args=('-T','cs_6_6','-E','main','-WX','-Ges','-O3','-HV','2021','gate.hlsl')
                run(dxc,*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-t-shift','1','0','-fvk-u-shift','2','0','-Fo',f+'.spv','-Fc','s.ll')
                assert 'DerivativeGroupQuadsKHR' in (wd/'s.ll').read_text()
                if not count:
                    run(dxc,*args,'-Fo','gate.dxil','-Fc','d.ll')
                    loads=len(re.findall(r'= call .*?@dx.op.textureLoad', (wd/'d.ll').read_text()))
                    assert loads==(4 if name=='old' else 1),loads
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for a,b in [
            ('class Harness {','struct Harness {'),
            ('return binding == 0 ?', 'if(binding==1)return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;\n        return binding == 0 ?'),
            ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),1},{Kind(2),5}}'),
            ('dp.poolSizeCount = 2;','dp.poolSizeCount = 3;'),
            ('features.pNext = &scalar;', '''auto deriv=Struct<VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR>(
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR);
            scalar.pNext=&deriv; features.pNext = &scalar;'''),
            ('d.pNext = &scalar;','''const char* ext=VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME;
            Require(deriv.computeDerivativeGroupQuads, "computeDerivativeGroupQuads is required");
            d.ppEnabledExtensionNames=&ext;d.enabledExtensionCount=1;d.pNext = &scalar;'''),
            ('>> passes) {','>> passes, uint32_t y) {'),
            ('vkCmdDispatch(command, groups, 1, 1);','vkCmdDispatch(command, groups, y, 1);')]:
            assert h.count(a)==1,a
            h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'input.inc').write_text(image[image.index('struct Input {'):image.index('\nint main()')])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+temp,
            TOOLS/'display_detail_quad_gate.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')


if __name__=='__main__':
    main()
