"""Compare glass-filter HDR bits using real sampled R32_FLOAT depth, including scaled targets
and texel-boundary coordinates. Optional FORWARD_GLASS_BENCH=1 times the isolated shader.
"""
from pathlib import Path
import os
import subprocess as sp
import tempfile
t=Path(__file__).resolve().parent
root=t.parent
SH=root/'shader/hlsl'

def block(source, marker):
    start=source.index(marker)
    return source[start:source.index("\n}",start)+2]

BEFORE=r'''float3 SampleGlassVisibleBackgroundAt(float2 uv)
{
    if (any(uv <= 0) || any(uv >= 1))
    {
        return 0.0f;
    }
    uint width, height, depthWidth, depthHeight;
    SceneColorTexture.GetDimensions(width, height);
    DepthTexture.GetDimensions(depthWidth, depthHeight);
    float2 extent = float2(max(width, 1u), max(height, 1u));
    float2 pixel = uv * extent - 0.5f;
    int2 base = (int2)floor(pixel);
    float2 fraction = frac(pixel);
    float3 sum = 0;
    float weightSum = 0;
    [unroll] for (uint y = 0; y < 2; ++y)
    {
        [unroll] for (uint x = 0; x < 2; ++x)
        {
            int2 p = clamp(base + int2(x, y), int2(0, 0), int2(width, height) - 1);
            float2 tapUv = (float2(p) + 0.5f) / extent;
            int2 dp =
                clamp((int2)(tapUv * float2(depthWidth, depthHeight)), int2(0, 0), int2(depthWidth, depthHeight) - 1);
            float depth = DepthTexture.Load(int3(dp, 0));
            float weight = (x == 0 ? 1 - fraction.x : fraction.x) * (y == 0 ? 1 - fraction.y : fraction.y);
            if (depth <= 0.0f)
            {
                sum += SceneColorTexture.Load(int3(p, 0)).rgb * weight;
                weightSum += weight;
            }
        }
    }
    return weightSum > 1e-5f ? sum / weightSum : 0.0f;
}'''

BEFORE_ROUGH=r'''float3 SampleGlassVisibleBackground(float3 origin, float3 direction, float roughness)
{
    float2 uv;
    if (!ProjectWorldToScreenCommon(origin + direction * 2000.0f, uv) || any(uv <= 0) || any(uv >= 1))
    {
        return 0.0f;
    }
    float3 c = SampleGlassVisibleBackgroundAt(uv);
    [branch] if (roughness > 0.01f)
    {
        uint width, height;
        SceneColorTexture.GetDimensions(width, height);
        float2 radius = saturate(roughness) * saturate(roughness) * 24.0f / float2(max(width, 1u), max(height, 1u));
        c = c * 0.5f + (SampleGlassVisibleBackgroundAt(uv + float2(radius.x, 0)) +
                        SampleGlassVisibleBackgroundAt(uv - float2(radius.x, 0)) +
                        SampleGlassVisibleBackgroundAt(uv + float2(0, radius.y)) +
                        SampleGlassVisibleBackgroundAt(uv - float2(0, radius.y))) * 0.125f;
    }
    return c;
}'''


def test_forward_glass_gather():
    source=(SH/'modelshaderPS.hlsl').read_text()
    after=block(source,'float3 SampleGlassVisibleBackgroundAt(')
    actual_rough=block(source,'float3 FilterGlassVisibleBackground(')+'\n'+block(source,'float3 SampleGlassVisibleBackground(')
    assert 'DepthTexture.GatherRed(LightingSampler' in after and 'DepthTexture.Load(' in after
    assert 'depthSrvDesc.Format = DXGI_FORMAT_R32_FLOAT;' in (root/'source/rendering/rendertargets.cpp').read_text()
    with tempfile.TemporaryDirectory(prefix='glass-gather-') as tmp:
        w=Path(tmp)
        run(w,after,actual_rough)

def run(w,after,actual_rough):
    h=(t/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    for a,b in [('class Harness {','struct Harness {'),('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;','VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==1 || binding==2 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==3?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),2},{Kind(3),1},{Kind(4),3}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;')]:
        assert h.count(a)==1;h=h.replace(a,b)
    (w/'harness.inc').write_text(h)
    image=(t/'lens_upsample_tile_vulkan.cpp').read_text()
    (w/'image.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
    header='''
    Texture2D<float4> SceneColorTexture:register(t0);
    Texture2D<float> DepthTexture:register(t1);
    SamplerState LightingSampler :register(s0);
    cbuffer Params:register(b0) {uint Mode, Len, Seed, W;}
    RWStructuredBuffer<uint4> Out:register(u0);
    static uint G,L;
bool ProjectWorldToScreenCommon(float3 p,out float2 uv){uv=p.xy;return p.z>0;}
    '''
    tail='''
    [numthreads(64,1,1)]void main(uint x:SV_DispatchThreadID)
    {
        if(x>=Len)return;
        uint wi,ht;SceneColorTexture.GetDimensions(wi,ht);
        float2 dst=float2(wi,ht),uv;
        uint v=(x+1u)*2654435761u + Seed;
        float2 aa=float2((v>>16)&65535u,v&65535u)/65535.f;
        if(Mode==0) uv=aa;
        else if(Mode==1)uv=(float2(x%wi,(x/wi)%ht)+.5)/dst;
        else if(Mode==2) {uint2 u=asuint((float2(x%wi,(x/wi)%ht)+.5)/dst);uv=asfloat(u+uint2((x%3)-1,((x/3)%3)-1));}
        else if(Mode==3) {uv=lerp(-1.f/dst,1.f+1.f/dst,aa);if(x&1u)uv.x=(x&2u)?(1.f-0.01f/dst.x):.01f/dst.x;else uv.y=(x&2u)?1.f-0.01f/dst.y:.01f/dst.y;}
        else if(Mode==4)uv=aa*0.999f+.0005f;
        else uv=(float2(x%wi,(x/wi)%ht)+.37f)/dst;
        G=L=0;
        float3 c=SampleGlassVisibleBackground(float3(uv,1),0.f,Mode<4?0.f:Mode==4?.34f:.85f);
        Out[x]=uint4(asuint(c),L|(G<<16));
    }
    '''
    for tag in ('old','new'):
        alg=(BEFORE if tag=='old' else after)
        hook='float depth = DepthTexture.Load'
        alg=alg.replace(hook,'++L; '+hook).replace('depths[k] = DepthTexture.Load','++L; depths[k] = DepthTexture.Load').replace('        depths = DepthTexture.GatherRed','        ++G;\n        depths = DepthTexture.GatherRed')
        for inst in (True,False):
          code=alg if inst else alg.replace('++L;','').replace('++G;','')
          (w/'probe.hlsl').write_text(header+code+(BEFORE_ROUGH if tag=="old" else actual_rough)+tail)
          args=['-T','cs_6_0','-E','main','-HV','2018','-O3','-Ges','-WX','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout']
          if not os.getenv('FORWARD_GLASS_FAST'):
              args+=['-Gis']
          for reg,b in [('b0',0),('t0',1),('t1',2),('s0',3),('u0',4)]:args+=['-fvk-bind-register',reg,'0',str(b),'0']
          sp.run([os.getenv('DXC','dxc'),*args,'probe.hlsl','-Fo',tag+('c' if inst else '')+'.spv'],cwd=w,check=True)
    sp.run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+str(root/'source'),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(w),t/'forward_glass_gather_vulkan.cpp','-l:libvulkan.so.1','-o','probe'],cwd=w,check=True)
    sp.run([w/'probe'],cwd=w,env={**os.environ,'XDG_CACHE_HOME':str(w/'cache')},check=True)


if __name__=='__main__':
    test_forward_glass_gather()
