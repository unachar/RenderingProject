"""AO demand during traced GI plus traced reflections. Real textures on a software Vulkan device."""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT=Path(__file__).resolve().parents[1]
HLSL=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'
RULE=' && !(suppressAmbientDiffuse && hasDxrReflection)'
PREFIX='''
cbuffer C: register(b0){float4 Flags, HdrFlags, RaytracingFlags;uint4 Mode;}
Texture2D<float> VisibilityBitmaskAO : register(t0);
Texture2D<float4> RaytracedVisibility : register(t1);
SamplerState TextureSampler : register(s0);
RWStructuredBuffer<uint4> Output:register(u0);
static uint2 hits; static uint expTests;
float AO(float2 uv){++hits.x;return VisibilityBitmaskAO.SampleLevel(TextureSampler,uv,0).r;}
float RT(float2 uv){++hits.y;return RaytracedVisibility.SampleLevel(TextureSampler,uv,0).g;}
struct Surface {float AO;};
static const uint kShadingClearCoat=1,kShadingSheen=2;
#define EnvironmentTexture RaytracedVisibility
[numthreads(64,1,1)]void Eval(uint i:SV_DispatchThreadID){
    bool opaqueReceiver = Mode.y==2u ? ((i&1u)!=0u) : Mode.y==1u;
    bool hasSurfaceReflection=Mode.z==2u ? i%3u==0u : Mode.z==1u;
    bool hasDxrReflection=Mode.w && (hasSurfaceReflection || (opaqueReceiver && RaytracingFlags.w>.5f));
    const bool suppressAmbientDiffuse=opaqueReceiver && HdrFlags.w>1.5f && Flags.w>0.0f;
    uint model=i%3u; float modelStrength=float(i%11u)*.1f;
    bool needsCoatEnvironment=model==kShadingClearCoat && modelStrength>0 && !hasDxrReflection;
    float2 screenUv=(float2(i%127u,i/127u)+.375f)/float2(127,65);
    float2 reflectionUV=screenUv;float maxMip=8.0f;
    float roughness=.04f+.04f*float(i%25u),NdotV=float(i%61u)/60.0f;
    float3 envSpecular=float3(1.5f,.97f,7.25f)*float(i%31u),specularWeight=float3(.025f,.45f,.95f);
    float oneMinusNdotV5=pow(1-NdotV,5);float3 irradiance=float3(1.25f,.23f,.92f),albedo=float3(.3f,.5f,.8f);
    float3 ambientDiffuse=suppressAmbientDiffuse?0:irradiance*albedo*(1+float(i%11u));
    Surface surface;surface.AO=float(int(i%13u)-1)*.1f;
    if(Mode.x){ if(i%17u==0u)surface.AO=asfloat(0x7fc00000u);if(i%19u==0u)surface.AO=asfloat(0xff800000u); }
    hits=0; expTests=0;
'''
SUFFIX='''    Output[i]=uint4(asuint(ambient),hits.x | hits.y << 8 | expTests << 16); }'''


def test_surface_traced_ao_demand():
    src=(HLSL/'SurfaceLighting.hlsli').read_text()
    start=src.index('    float materialAo =',src.index('float3 EvaluateSurfaceEnvironment('))
    tail=src[start:src.index('    if (!useTracedScene)',start)]
    assert tail.count(RULE)==1
    assert 'suppressAmbientDiffuse = opaqueReceiver && HdrFlags.w > 1.5f && Flags.w > 0.0f;' in src
    assert 'hasDxrReflection = hasSurfaceReflection || (opaqueReceiver && RaytracingFlags.w > 0.5f);' in src
    assert src.count('float3 ambientDiffuse = float3(0.0f, 0.0f, 0.0f);')==1
    assert 'if (!suppressAmbientDiffuse)\n    {\n        ambientDiffuse = ' in src
    assert 'ambientDiffuse * materialAo + ambientSpecular * specularOcclusion' in tail
    a=tail.index('    float specularOcclusion =');b=tail.index('    float3 ambientSpecular',a)
    oldExpr='    float specularOcclusion =\n        saturate(pow(max(NdotV + materialAo, 0.0f), exp2(-16.0f * roughness - 1.0f)) - 1.0f + materialAo);\n'
    assert 'if (!hasDxrReflection)' in tail[a:b]
    old=(tail[:a]+oldExpr+tail[b:]).replace(RULE,'').replace('ambientSpecular * specularOcclusion','ambientSpecular * (hasDxrReflection ? 1.0f : specularOcclusion)')
    with tempfile.TemporaryDirectory(prefix='surface-traced-ao-') as scratch:
        wd=Path(scratch)
        def run(*cmd):subprocess.run([str(k) for k in cmd],cwd=wd,check=True)
        binds=[]
        for sym,index in [('b0',0),('t0',1),('t1',2),('s0',3),('u0',4)]:
            binds += ['-fvk-bind-register',sym,'0',str(index),'0']
        dxc=os.getenv('DXC','dxc')
        for tag,body in [('old',old),('now',tail)]:
            for count in (False,True):
                if count:
                    if tag=='old': body=body.replace('    float specularOcclusion =','    ++expTests; float specularOcclusion =')
                    else: body=body.replace('        specularOcclusion =','        ++expTests; specularOcclusion =')
                    body=body.replace('VisibilityBitmaskAO.SampleLevel(TextureSampler, screenUv, 0).r','AO(screenUv)').replace('RaytracedVisibility.SampleLevel(TextureSampler, screenUv, 0).g','RT(screenUv)')
                (wd/'test.hlsl').write_text(PREFIX+body+SUFFIX)
                run(dxc,'-T','cs_6_0','-E','Eval','-Ges','-O3','-WX','-HV','2018','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*binds,'test.hlsl','-Fo',tag+str(int(count))+'.spv')
        h=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for old,new in [('class Harness {','struct Harness {'),
            ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', 'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding<=2?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==3?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
            ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),2},{Kind(3),1},{Kind(4),3}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;')]:
            assert h.count(old)==1
            h=h.replace(old,new)
        (wd/'harness.inc').write_text(h)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'image.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source'),'-I'+str(wd),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),TOOLS/'surface_traced_ao_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')

if __name__=='__main__':
    test_surface_traced_ao_demand()
