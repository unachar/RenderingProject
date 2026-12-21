"""Differential GPU reconstruction for two material gradient samples from the same triangle."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

TOOLS=Path(__file__).resolve().parent
ROOT=TOOLS.parent
INC=ROOT/'shader/hlsl'
SRC=INC/'VisibilityReconstruct.hlsli'
HEAD="""
#include "GpuSceneCommon.hlsli"
struct PSInput3D {float4 Position;float3 Normal;float2 TexCoord;float4 Diffuse;float3 WorldPos,ViewPos,CameraPos;uint InstanceID;float3 SniVector;};
StructuredBuffer<GPUInstanceData> gSceneInstances:register(t0);
cbuffer C:register(b0){row_major float4x4 View,Projection;float3 CameraPos;uint Pad;};
struct Q{uint4 id;float2 pixel;uint2 extent;};
StructuredBuffer<Q> Queries:register(t4);
RWStructuredBuffer<uint4> Result:register(u0);
static uint triReads;
"""
TAIL="""
[numthreads(64,1,1)]void Evaluate(uint i:SV_DispatchThreadID){
    Q q=Queries[i]; PSInput3D x,y,v; bool vx,vy; float3 bary;
    triReads=0;
    ReconstructGradientPair(q.id,q.pixel,q.extent,x,y,vx,vy);
    uint pairReads=triReads;
    bool ok=ReconstructWithBarycentrics(q.id,q.pixel,q.extent,v,bary);
    uint at=15*i;
    Result[at++]=uint4(ok,vx,vy,pairReads);
    Result[at++]=asuint(float4(bary,0));
    Result[at++]=asuint(v.Position); Result[at++]=asuint(float4(v.WorldPos,v.TexCoord.x));
    Result[at++]=asuint(float4(v.Normal,v.TexCoord.y));Result[at++]=asuint(v.Diffuse);
    Result[at++]=asuint(x.Position); Result[at++]=asuint(float4(x.WorldPos,x.TexCoord.x));
    Result[at++]=asuint(float4(x.Normal,x.TexCoord.y));Result[at++]=asuint(x.Diffuse);
    Result[at++]=asuint(y.Position); Result[at++]=asuint(float4(y.WorldPos,y.TexCoord.x));
    Result[at++]=asuint(float4(y.Normal,y.TexCoord.y));Result[at++]=asuint(y.Diffuse);
    Result[at++]=asuint(float4(x.ViewPos,v.ViewPos.z));
}
[numthreads(64,1,1)]void Timing(uint i:SV_DispatchThreadID){
    Q q=Queries[i]; PSInput3D x,y; bool vx,vy;
    ReconstructGradientPair(q.id,q.pixel,q.extent,x,y,vx,vy);
    Result[i]=asuint(float4((vx ? x.TexCoord : 0) + (vy ? y.TexCoord : 0),
          dot(x.WorldPos-y.WorldPos,float3(.6,.15,.25)),dot(x.Normal,y.Normal)));
}
"""


def main():
    dxc=os.getenv('DXC','dxc')
    src=SRC.read_text(encoding='utf-8-sig')
    decl=src[src.index('ByteAddressBuffer Vertices'):src.index('// Invariant attributes')]
    decl=decl.replace('t33','t1').replace('t34','t2').replace('t35','t3')
    before=(TOOLS/'visibility_triangle_reference.hlsli').read_text()
    after=src[src.index('struct VisibilityTriangle'):src.index('#if GEOMETRIC_SPECULAR_AA')]
    with tempfile.TemporaryDirectory(prefix='triangle-pair-') as t:
        wd=Path(t)
        def run(*args):subprocess.run(args,check=True,cwd=wd)
        for name,body in [('old',before),('new',after)]:
            for entry,count in [('Evaluate',False),('Evaluate',True),('Timing',False)]:
                b=body.replace('uint4 geometry =','++triReads; uint4 geometry =') if count else body
                (wd/'case.hlsl').write_text(HEAD+decl+b+TAIL)
                args=('-T','cs_6_0','-E',entry,'-WX','-Ges','-O3','-I',str(INC),'case.hlsl')
                file=name+('Count' if count else '')+entry
                run(dxc,*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-fvk-t-shift','1','0','-fvk-u-shift','6','0','-Fo',file+'.spv')
                if entry=='Timing':
                    run(dxc,*args,'-Fo','fixture.dxil','-Fc','fixture.ll')
                    asm=(wd/'fixture.ll').read_text()
                    loads=len(re.findall(r' = call .*?@dx.op.(?:rawBufferLoad|bufferLoad)',asm))
                    assert loads>0
                    if name=='old':
                        old_loads=loads
                    else:
                        assert loads<old_loads, (old_loads,loads)
                    print(f'{name} gradient fixture: {loads} DXIL buffer load sites',flush=True)
        (wd/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+t,
            TOOLS/'visibility_triangle_pair_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run('./test')
        if os.getenv('VISIBILITY_PRODUCTION_DXC','1')=='1':
            for file in ('GPUDrivenVisibilityResolveCS.hlsl','GPUDrivenDisplayDetailCS.hlsl'):
                for aa in (0,1):
                    for bind in (0,1):
                        run(dxc,'-T','cs_6_6','-E','main','-WX','-Ges','-O3','-HV','2021','-I',INC,
                            '-DGEOMETRIC_SPECULAR_AA='+str(aa),'-DRP_BINDLESS='+str(bind),'-DRP_TEXTURE_HEAP_BASE=0',
                            INC/file,'-Fo','production.dxil')


if __name__=='__main__':
    main()
