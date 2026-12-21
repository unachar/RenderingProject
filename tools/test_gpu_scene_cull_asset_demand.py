"""Full-entry differential for culling before random mesh/material metadata reads."""
import os
from pathlib import Path
import subprocess
import tempfile

TOOLS=Path(__file__).resolve().parent
ROOT=TOOLS.parent
SRC=ROOT/'shader/hlsl/GpuSceneCullCS.hlsl'
INC=SRC.parent


def original(src):
    # Freeze the former shader ordering and single-plane escape, independently
    # of the new paired loop; the declarations and index guards stay shared.
    return src[:src.index('    if (EnableFrustum')]+'''
    const uint vertexCount = Meshes[meshIndex].VertexCount;
    const uint parameterCount = Materials.Load(materialIndex * GPU_SCENE_MATERIAL_STRIDE + 48u);
    if (vertexCount == 0u || parameterCount > GPU_SCENE_MATERIAL_PARAMETER_VECTORS)
    { Visibility[id] = 0u; return; }
    if (EnableFrustum == 0u || (flags & 2u) == 0u)
    { Visibility[id] = 1u; return; }
    const float3 boundsCenter = Instances[id].BoundsCenter.xyz;
    const float3 boundsExtents = Instances[id].BoundsExtents.xyz;
    [unroll] for(uint i=0;i<6;++i){
        const float4 plane = FrustumPlanes[i];
        const float distance=dot(plane.xyz,boundsCenter)+plane.w;
        const float projected=dot(abs(plane.xyz),boundsExtents);
        if(distance < -projected) { Visibility[id]=0u; return; }
    }
    Visibility[id]=1u;
}
'''


def measure(src):
    return ('RWStructuredBuffer<uint2> Work : register(u1);\n'+src.replace(
        'const uint id = dispatch.x;', 'const uint id = dispatch.x; uint2 work = 0u;').replace(
        'const uint vertexCount =','work.x += 2u; const uint vertexCount =').replace(
        'const float4 plane =','++work.y; const float4 plane =').replace(
        'const float4 planeB =','++work.y; const float4 planeB =').replace(
        'return;','Work[id]=work; return;').rstrip()[:-1]+'    Work[id]=work;\n}\n')


def main():
    src=SRC.read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory(prefix='gpu-scene-asset-demand-') as temp:
        wd=Path(temp)
        def run(*args):subprocess.run(args,check=True,cwd=wd)
        dxc=os.getenv('DXC','dxc')
        args=('-WX','-Ges','-O3','-I',str(INC),'-E','main')
        for sm in ('cs_6_0','cs_6_5','cs_6_6'):
            run(dxc,*args,'-T',sm,SRC,'-Fo','prod.dxil')
        for label,code in [('old',original(src)),('new',src)]:
            for counted in (False,True):
                (wd/'test.hlsl').write_text(measure(code) if counted else code)
                run(dxc,*args,'-T','cs_6_0','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-fvk-t-shift','1','0','-fvk-u-shift','4','0','test.hlsl','-Fo',label+('Count' if counted else '')+'.spv')
        (wd/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+temp,
            TOOLS/'gpu_scene_cull_asset_demand.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')


if __name__=='__main__':
    main()
