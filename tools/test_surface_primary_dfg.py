"""Direct/IBL DFG sharing: actual material & environment code, software-Vulkan LUT and Forward analytic modes."""
from pathlib import Path
import os
import subprocess
import tempfile
import test_reflection_daylight as daylight

ROOT=Path(__file__).resolve().parents[1]
HLSL=ROOT/'shader/hlsl'
TOOLS=ROOT/'tools'

def test_surface_primary_dfg():
    surface=(HLSL/'SurfaceLighting.hlsli').read_text()
    forward=(HLSL/'modelshaderPS.hlsl').read_text()
    deferred=(HLSL/'DeferredLightingPS.hlsl').read_text()
    assert surface.count('return pbrPrecomputed.PrimaryDfgSource;')==4, 'return cached DFG on every aggregate exit'
    for source in (deferred,forward):
        assert source.count('const float2 primaryDfgSource =')==1
        assert source.count('true, primaryDfgSource)')==1
    # ShadeDeferred and ShadeForward pass the very same surface parameters as the direct-light producer.
    assert 'materialShadowFilterRadius, pbr, viewDir, baseColor.rgb, material.rgb,' in deferred
    assert 'In.Position.xy, filterRadius, true, viewDir, surface.BaseColor,' in forward
    assert 'float2 dfg = hasPrimaryDfg ? DecodePrimaryDfg(primaryDfgSource) : SampleDfg(NdotV, roughness);' in surface
    h=daylight.fixture().split('RWTexture2D<uint> Result;')[0]
    # Reuse the existing controlled environment/probe/sky returns, but bind the actual
    # amplitude LUT through a sampled image; the folded Forward path uses the real approximation.
    h=h.replace('static const float4 QualityFlags = 0, CloudTrace = 0, SceneRayFlags = 0;', '''
static float4 QualityFlags;
static const float4 CloudTrace=0,SceneRayFlags=0;
cbuffer Mode : register(b0) {uint4 C;}
Texture2D<float2> LtcAmplitudeLut : register(t9);
SamplerState PbrLutSampler : register(s9);
static uint evals;
RWStructuredBuffer<uint4> Out : register(u0);
#include "PbrMicrofacet.hlsli"''')
    a=surface.index('struct PbrSurfacePrecomputed');b=surface.index('float3 EvaluatePbrLobes(',a)
    h+=surface[a:b]
    # Rebuild the former production SampleDfg, precompute and IBL path, not a
    # formula that happens to consume the same optimized sample as the new path.
    oldH=h
    a=oldH.index('float2 SamplePrimaryDfgSource(float');b=oldH.index('float2 DecodePrimaryDfg(',a)
    c=oldH.index('// 単一散乱',b)
    legacySample=oldH[a:b].replace('float2 SamplePrimaryDfgSource(', 'float2 SampleDfg(').replace(
        'return LtcAmplitudeLut.SampleLevel(PbrLutSampler, PbrLutUv(NdotV, roughness), 0);',
        'float2 amplitude=LtcAmplitudeLut.SampleLevel(PbrLutSampler, PbrLutUv(NdotV, roughness), 0); return float2(amplitude.x-amplitude.y,amplitude.y);')
    oldH=oldH[:a]+legacySample+oldH[c:]
    oldH=oldH.replace('float2 PrimaryDfgSource;', 'float2 Dfg;').replace('pbr.PrimaryDfgSource = float2(0.0f, 0.0f);','pbr.Dfg = float2(0.0f, 0.0f);')
    oldH=oldH.replace('pbr.PrimaryDfgSource = SamplePrimaryDfgSource(pbr.NdotV, pbr.Roughness);','pbr.Dfg = SampleDfg(pbr.NdotV, pbr.Roughness);').replace('const float2 dfg = DecodePrimaryDfg(pbr.PrimaryDfgSource);','const float2 dfg = pbr.Dfg;')
    oldH=oldH.replace('hasPrimaryDfg ? DecodePrimaryDfg(primaryDfgSource) : SampleDfg(NdotV, roughness)','SampleDfg(NdotV, roughness)')
    assert 'DecodePrimaryDfg(' not in oldH and 'SamplePrimaryDfgSource(' not in oldH
    core='''
[numthreads(64,1,1)]void Check(uint i:SV_DispatchThreadID) {
    bool energy = C.x!=0u;
    QualityFlags.x=energy?1.f:0.f;
    g_ShadingModel.Model = C.y==0u ? i%8u : C.y-1u;
    g_ShadingModel.Strength=float(i%33u)*(1.f/32.f);
    SkyParameters=float4(1,(i%17u)/16.f,0,0);
    Flags.w=(C.z & 1u)!=0u; HdrFlags=float4(0,0,(C.z&2u)!=0u,(C.z>>2u)%3u);
    RaytracingFlags=float4(1,1,0,(C.z&4u)!=0u);
    RaytracedVisibility.value=float4(.3,.6,0,1); VisibilityBitmaskAO.value=.92f;
    RaytracedReflections.value=float4(.116,.88,1.73,1);EnvironmentTexture.value=float4(.75,.9,.13,1);
    DeinterleavedSSGI.value=float4(.05,.13,.31,1);
    ReflectionProbeSettings[0].x=0;
    float3 n=normalize(float3(float(int(i%59u)-28)*.025f,float(int(i%41u)-20)*.04f,1));
    float3 v=normalize(float3(float(int(i%49u)-24)*.034f,float(int(i%13u)-6)*.19f,float(int(i%71u)-35)*.039f));
    if(i%11u==0u)v=n;else if(i%13u==0u)v=-n;
    float3 albedo=float3(.03f,.2f+float(i%33u)*.13f,.41f+float(i%35u)*.03f);
    float3 m=float3(float(i%29u)/28.f,float(int(i%257u)-12)/231.f,float(i%11u)*.15f);
    SurfaceData s=BuildLightingSurface(float4(albedo,1),n,m,float4(.05,.16,.38,float(i%67u)/66.f));
    float2 uv=float2(i%127u,i/127u)/float2(127,65);
    evals=0;
    PbrSurfacePrecomputed p=BuildPbrSurfacePrecomputed(n,v,albedo,m,.34f);
    float3 light=p.EnergyCompensation*(.02f+.33f*float(i%7u));
    bool wantOpaque=(C.z&8u)!=0u, reflected=(C.z&16u)!=0u;
    float3 color=EvaluateSurfaceEnvironment(s,v,float3(1,0,0),uv,.34f,light,wantOpaque,reflected,float3(.2,.33,.78),@USE@,p.PrimaryDfgSource);
    Out[i]=uint4(asuint(color),evals);
}
'''
    with tempfile.TemporaryDirectory(prefix='surface-primary-dfg-') as tmp:
        wd=Path(tmp)
        def run(*cmd):subprocess.run([str(v) for v in cmd],cwd=wd,check=True)
        dxc=os.getenv('DXC','dxc')
        for lut in (False,True):
            for count in (False,True):
                for reuse in (False,True):
                    base=h if reuse else oldH
                    sample='SamplePrimaryDfgSource' if reuse else 'SampleDfg'
                    needle=f'float2 {sample}(float NdotV, float roughness)\n{{'
                    assert needle in base
                    if count: base=base.replace(needle,needle+'\n++evals;')
                    entry=core.replace('@USE@','true' if reuse else 'false')
                    if not reuse: entry=entry.replace('false,p.PrimaryDfgSource);','false,float2(0,0));')
                    (wd/'main.hlsl').write_text(base+entry)
                    args=['-DSURFACE_PBR_LUTS=1'] if lut else []
                    binds=[]
                    for r,n in [('b0',0),('t9',1),('s9',2),('u0',3)]:binds+=['-fvk-bind-register',r,'0',str(n),'0']
                    run(dxc,'-O3','-WX','-Ges','-HV','2021','-I',HLSL,'-T','cs_6_5','-E','Check','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*args,*binds,'main.hlsl','-Fo',f'{int(lut)}{int(count)}{int(reuse)}.spv')
        boiler=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        for old,new in [('class Harness {','struct Harness {'),
            ('VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;',
             'VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding==1?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==2?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),
            ('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),1},{Kind(1),1},{Kind(2),1},{Kind(3),4}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;')]:
            assert boiler.count(old)==1
            boiler=boiler.replace(old,new)
        (wd/'harness.inc').write_text(boiler)
        image=(TOOLS/'lens_upsample_tile_vulkan.cpp').read_text()
        (wd/'image.inc').write_text(image[image.index('struct Input {'):image.index('int main()')])
        run(os.getenv('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-I'+str(ROOT/'source'),'-I'+str(wd),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),TOOLS/'surface_primary_dfg_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')

if __name__=='__main__':
    test_surface_primary_dfg()
