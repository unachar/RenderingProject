"""Run the production POM secondary marcher/eligibility on software Vulkan. Does not time whole frames."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
SH=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'


def block(src, token, end='\n}'):
    start=src.index(token)
    return src[start:src.index(end,start)+len(end)]


def test_forward_pom_demand():
    forward=(SH/'modelshaderPS.hlsl').read_text()
    surface=(SH/'MaterialSurface.hlsli').read_text()
    lighting=(SH/'SurfaceLighting.hlsli').read_text()
    # The gated visibility is used only on a non-decal CB light. No fallback or M7 call reads it.
    assert lighting.count('shadowVisibility *= g_PomSelfShadow;')==1
    assert lighting.index('else if (cbIndex >= 0)')<lighting.index('shadowVisibility *= g_PomSelfShadow;')<lighting.index('else if (gridCastShadow')
    assert 'if (lightIndex >= (uint)count' in lighting and 'AccumulateSurfaceLight(-1, gridLight.' in lighting
    assert forward.index('clip(baseColor.a - (1.0f / 255.0f));') < forward.index('if (pom.Active && LightCount.x')
    classify=forward[forward.index('    bool transparent = IsMaterialClassForward('):forward.index('#ifdef POM_HAS_MAIN_LIGHT',forward.index('    bool transparent = IsMaterialClassForward('))]
    guard=forward[forward.index('    bool usesShadowedSurface'):forward.index('#endif',forward.index('    bool usesShadowedSurface'))]
    decl=block(surface,'struct AssetParallaxResult','\n};')
    sample=block(surface,'float SampleParallaxDepthLevel(').replace('{','{\n    ++fetch.x;',1)
    march=block(surface,'float AssetParallaxSelfShadow(').replace('float surfaceDepth = 1.0f - ProceduralTexture::Scalar','++fetch.y; float surfaceDepth = 1.0f - ProceduralTexture::Scalar')
    toon=(SH/'ToonLighting.hlsli').read_text()
    common='''
#include "ProceduralTexture.hlsli"
cbuffer Params : register(b0) { uint4 Flags; }
Texture2D Height : register(t0);
SamplerState g_SamplerState : register(s0);
RWStructuredBuffer<uint4> Results : register(u0);
#define LoadMaterialTexture(i) Height
#define MGSPEC_HAS(x) true
static uint2 fetch;
static float g_PomSelfShadow = 1.0f;
static float3 g_PomSelfShadowLight = 0;
float3 PomMainLightDirection(float3 p) { return normalize(float3(p.x,p.y,0.4f)); }
''' +block(toon,'bool IsLiveToonEyeClass(')+block(toon,'bool IsLiveToonClass(')+block(forward,'float IsMaterialClassForward(')+decl+sample+march
    entry='''
[numthreads(64,1,1)] void main(uint id : SV_DispatchThreadID)
{
    float shaderClass = Flags.y==0 ? (float)(id%19) : Flags.y==1 ? 10.0f : Flags.y==2 ? 11.0f : (id%73)*.25f;
    uint MaterialIsTransparent = Flags.w==0 ? (id%11==0u) : 0;
    float4 LightCount = Flags.x==0?0.0f:Flags.x==1?5.0f:float(id%3);
    float coverage = Flags.z==0 ? 1 : Flags.z==1 ? 0 : (id%4==0 ? .001f : id%4==1 ? (1.0f/255.0f) : .75f);
    struct Interpolated {float3 WorldPos;}; Interpolated In;
    In.WorldPos=float3(.3f+(id%5)*.13f,-.42f+(id%7)*.12f,.2);
    AssetParallaxResult pom=(AssetParallaxResult)0;
    pom.Uv=float2((id%127)*.01f,(id/127)*.017f);
    pom.HitDepth=(id%23==0 ? .00001f : .11f+(id%17)*.047f);
    pom.DepthScale=.05f; pom.MaxSteps=64;pom.HeightLod=0;pom.PixelsPerUv=260;pom.TexelsPerUv=120;
    pom.Active=(id%13!=0);pom.Tangent=float3(1,0,0);pom.Bitangent=float3(0,1,0);pom.Normal=float3(0,0,1);
    pom.HeightNoise.Width=(id%2)*64;pom.HeightNoise.Kind=5;pom.HeightNoise.BricksX=9;pom.HeightNoise.BricksY=13;
    pom.HeightNoise.Mortar=.1f;pom.HeightNoise.Contrast=1.f;pom.HeightNoise.Frequency=4.f;
@CLASSES@
    fetch=0;
@OLD@
    if (coverage < 1.0f/255.0f) { Results[id]=uint4(0,0,fetch); return; }
@NEW@
    // Follow the three consumer families (toon, PBR/transparent, legacy), not the new gating expression.
    bool direct=false;
    if (IsLiveToonClass(shaderClass) && !transparent) direct=true;
    else if (pbr || transparent || btdf || bsdf) direct=true;
    else if (shadow || lit || brdf) direct=true;
    // An empty constant-buffer list cannot invoke its light accumulator.
    float vis = direct && LightCount.x>0 ? g_PomSelfShadow : 1.f;
    Results[id]=uint4(asuint(coverage),asuint(vis),fetch);
}
'''.replace('@CLASSES@',classify)
    old='if(pom.Active) { g_PomSelfShadowLight=PomMainLightDirection(In.WorldPos); g_PomSelfShadow=AssetParallaxSelfShadow(pom,g_PomSelfShadowLight,g_SamplerState); }'
    h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
    for a,b in [('class Harness {','struct Harness {'),('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
'''VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==1?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==2?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'''),
                ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),1},{Kind(2),1},{Kind(3),4}}'),
                ('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;')]:
        assert h.count(a)==1
        h=h.replace(a,b)
    with tempfile.TemporaryDirectory(prefix='forward-pom-') as tmp:
        wd=Path(tmp)
        def run(args): subprocess.run(list(map(str,args)),check=True,cwd=wd,env={**os.environ,'XDG_CACHE_HOME':str(wd/'cache')})
        (wd/'harness.inc').write_text(h)
        inp=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'image.inc').write_text(inp[inp.index('struct Input {'):inp.index('int main()')])
        bindings=[]
        for reg,space,b in [('b0',0,0),('t0',0,1),('s0',0,2),('u0',0,3),('t0',15,4),('u0',15,5)]:
            bindings+=['-fvk-bind-register',reg,str(space),str(b),'0']
        dxc=os.getenv('DXC','dxc')
        for tag,fragment in [('before',entry.replace('@OLD@',old).replace('@NEW@','')),('after',entry.replace('@OLD@','').replace('@NEW@',guard))]:
            (wd/'probe.hlsl').write_text(common+fragment)
            run([dxc,'-T','cs_6_0','-E','main','-Ges','-WX','-O3','-Gis','-I',SH,'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*bindings,'probe.hlsl','-Fo',tag+'.spv'])
        run([os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source'),'-I'+str(wd),
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),TOOLS/'forward_pom_demand_vulkan.cpp','-l:libvulkan.so.1','-o','run'])
        run([wd/'run'])


if __name__=='__main__':
    test_forward_pom_demand()
