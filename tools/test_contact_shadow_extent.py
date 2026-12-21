"""DXIL contract + software Vulkan comparison for Forward+/Deferred contact-shadow depth reads.
DXC/VULKAN_INCLUDE select local toolchain. CONTACT_BENCH=1 adds optional paired llvmpipe timings.
The only optimization is pass-invariant dimensions; exact texels and per-step world reconstructions remain.
"""
from pathlib import Path
import os,subprocess,tempfile
R=Path(__file__).resolve().parents[1];T=R/'tools';S=R/'shader/hlsl'
def check(W):
    H=(T/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    for a,b in [('class Harness {','struct Harness {'),('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', 'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==1 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),1},{Kind(4),5}}'),('dp.poolSizeCount = 2;', 'dp.poolSizeCount = 3;')]:
     assert H.count(a)==1;H=H.replace(a,b)
    (W/'harness.inc').write_text(H)
    I=(T/'lens_upsample_tile_vulkan.cpp').read_text();(W/'image.inc').write_text(I[I.index('struct Input {'):I.index('int main()')])
    common=(S/'common.hlsl').read_text()
    world=common[common.index('float3 WorldToScreenUV(float3 worldPos)\n{'):];world=world[:world.index('\n}')+2]
    prefix='''
    #include "noise.hlsl"
    cbuffer C:register(b0){float4x4 PPViewProjection,PPInvViewProjection;float4 PPCameraPos,ShadowRuntimeGlobal;uint4 Mode;};
    Texture2D<float> DepthTexture:register(t0);
    RWStructuredBuffer<uint4> Output:register(u0);
    static uint calls,loads,addresses;
    void getSize(out uint w,out uint h){++calls;DepthTexture.GetDimensions(w,h);}
    float readDepth(int3 pixel){++loads;addresses=addresses*16777619u ^ (asuint(pixel.x)+65537u*asuint(pixel.y));return DepthTexture.Load(pixel);}
    '''+world+'\n'
    tail='''
    [numthreads(64,1,1)] void Eval(uint i:SV_DispatchThreadID){
      uint2 p=uint2(i%256u,i/256u);
      float2 uv=(p+float2(.37,.51))/256.f;
      float z=.6f + (i%13u)*.000002f;
      float2 ndc=uv*float2(2,-2)+float2(-1,1);
      float4 pt=mul(float4(ndc,z,1),PPInvViewProjection);
      float3 world=pt.xyz/pt.w,normal=normalize(float3(.03f,.7f,.94f)), light;
      switch(Mode.x){
        case 0:light=normalize(world-PPCameraPos.xyz);break;
        case 1:light=normalize(float3(.07,-.02,.92));break;
        case 2:light=normalize(float3(.4f,.7f,.2f));break;
        case 3:light=float3(0,.99f,.01f);break;
        default:light=normalize(float3(frac(float(i)*.13f)-.5f,frac(float(i)*.29f)-.5f,.45f));break;
      }
      calls=loads=addresses=0;float v=SampleContactShadow(world,normal,light);
      Output[i]=uint4(asuint(v),calls,loads,addresses);
    }
    '''
    def run(*a):subprocess.run(list(map(str,a)),cwd=W,check=True,env={**os.environ,'XDG_CACHE_HOME':str(W/'cache')})
    source=(S/'SurfaceLighting.hlsli').read_text()
    now=source[source.index('float LoadContactDepth('):source.index('float DistanceToBoxSdf(')]
    before=now.replace('float LoadContactDepth(float2 uv, uint width, uint height)\n{',
        'float LoadContactDepth(float2 uv)\n{\n    uint width,height;\n    DepthTexture.GetDimensions(width,height);').replace(
        'LoadContactDepth(projected.xy, depthWidth, depthHeight);','LoadContactDepth(projected.xy);')
    assert before!=now
    dxc=os.environ.get('DXC','dxc')
    for tag,src in [('legacy',before),('candidate',now)]:
        for count in (0,1):
            seg=src if not count else src.replace('DepthTexture.Load(','readDepth(').replace('DepthTexture.GetDimensions(','getSize(')
            (W/'kernel.hlsl').write_text(prefix+seg+tail)
            args=[dxc,'-I',S,'-Ges','-WX','-O3','-HV','2021','-T','cs_6_5','-E','Eval']
            nm=tag+str(count)
            run(*args,'kernel.hlsl','-Fo',nm+'.dxil','-Fc',nm+'.ll')
            if not count:
                ll=(W/(nm+'.ll')).read_text()
                assert ll.count('call %dx.types.Dimensions @dx.op.getDimensions')==(2 if tag=='legacy' else 1)
                assert ll.count('call %dx.types.ResRet.f32 @dx.op.textureLoad')==1
            run(*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-fvk-bind-register','b0','0','0','0',
                '-fvk-bind-register','t0','0','1','0','-fvk-bind-register','u0','0','4','0','kernel.hlsl','-Fo',nm+'.spv')
    run(os.environ.get('CXX','c++'),'-std=c++20','-O2','-Wall','-Wextra','-Werror','-I'+str(W),
        '-I'+os.environ.get('VULKAN_INCLUDE','/usr/include'),'-I'+str(R/'source'),T/'contact_shadow_extent_vulkan.cpp','-l:libvulkan.so.1','-o','run')
    run(W/'run')
def test():
    with tempfile.TemporaryDirectory(prefix='contact-extent-') as td:check(Path(td))
if __name__=='__main__':test()
