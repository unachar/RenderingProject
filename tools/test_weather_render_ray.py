"""Execute production reverse-Z weather ray reconstruction on software Vulkan."""
from pathlib import Path
import os, subprocess, tempfile
ROOT=Path(__file__).resolve().parents[1]
SRC=r'''
#include "WeatherRenderRay.hlsli"
RWStructuredBuffer<uint> Results : register(u1);
uint Probe(bool ortho, bool rotated, float2 uv, float depth, float meters, float3 expectedOrigin, float3 expectedDirection, float expectedLength){
    // Inverse of an infinite reverse-Z projection (near=.25) or finite ortho (near=1, far=101).
    float4x4 invP=ortho?float4x4(4,0,0,0,0,2,0,0,0,0,-100,0,0,0,101,1)
                        :float4x4(2,0,0,0,0,1,0,0,0,0,0,4,0,0,1,0);
    float4x4 invV=rotated?float4x4(0,0,-1,0,0,1,0,0,1,0,0,0,0,0,0,1)
                           :float4x4(1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1);
    float3 rayOrigin,rayDir; float dist;
    bool ok=WeatherBuildRay(uv,depth,mul(invP,invV),ortho,meters,rayOrigin,rayDir,dist);
    if(rotated){expectedOrigin=float3(expectedOrigin.z,expectedOrigin.y,-expectedOrigin.x);expectedDirection=float3(expectedDirection.z,expectedDirection.y,-expectedDirection.x);}
    return !ok || any(abs(rayOrigin-expectedOrigin)>0.002) || any(abs(rayDir-expectedDirection)>0.0002) || abs(dist-expectedLength)>0.02;
}
[numthreads(1,1,1)] void Check(){
    uint bad=0;
    bad+=Probe(false,false,float2(.5,.5),.025,2,float3(0,0,0),float3(0,0,1),20);
    bad+=Probe(false,true,float2(.75,.25),.025,1,0,normalize(float3(1,.5,1)),15);
    bad+=Probe(false,false,float2(.75,.25),0,1,0,normalize(float3(1,.5,1)),24000);
    bad+=Probe(true,false,float2(.75,.25),.5,2,float3(4,2,2),float3(0,0,1),100);
    bad+=Probe(true,true,float2(.75,.25),0,1,float3(2,1,1),float3(0,0,1),100);
    Results[0]=bad;
}
'''
with tempfile.TemporaryDirectory() as d:
    p=Path(d); (p/'ray.hlsl').write_text(SRC)
    dxc=os.getenv('DXC','dxc')
    for extra in [[], ['-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register','u1','0','4','0']]:
        subprocess.run([dxc,'-I',str(ROOT/'shader/hlsl'),'-E','Check','-T','cs_6_0','-O3','-Ges','-WX',*extra,'-Fo',str(p/('ray.spv' if extra else 'ray.dxil')),str(p/'ray.hlsl')],check=True)
    harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    (p/'test.cpp').write_text(harness+r"""
int main(){ Harness h; h.Init(); Buffer result; h.Alloc(result,4); h.Bind(4,result);
    auto ps=h.Compile("ray.spv","Check"); h.Dispatch({{ps,1}});
    Require(*static_cast<uint32_t*>(result.data)==0,"weather ray mismatch"); }
""")
    subprocess.run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),str(p/'test.cpp'),'-l:libvulkan.so.1','-o',str(p/'test')],cwd=p,check=True)
    subprocess.run([str(p/'test')],cwd=p,check=True)
print('Weather rays: reverse-Z perspective/ortho, rotation, clear-depth and metre conversion PASS')
