"""Actual moon atmosphere, cloud medium and PBR; the visibility query is a controlled test input.
Requires DXC, C++17 and a software Vulkan ICD. Set SURFACE_MOON_BENCH=1 for timing.
"""
from pathlib import Path
import os,subprocess,tempfile
ROOT=Path(__file__).resolve().parents[1];TOOL=ROOT/'tools';SH=ROOT/'shader/hlsl'
def fun(src,name):i=src.index(name);return src[i:src.index('\n}',i)+2]
pre='''
#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
cbuffer Fixtures: register(b13){float4 SkySunDirection,SkyParameters,AtmosphereParams0,SceneRayFlags,QualityFlags,SceneRayParameters;uint4 Mode;}
#include "CloudMedium.hlsli"
#include "CelestialLighting.hlsli"
#include "ThinFilm.hlsli"
#include "PbrMicrofacet.hlsli"
static const float g_LightSpecularScale=1;
static uint4 calls;
static float visibility;
float3 CountMoon(){ ++calls.x;return VirtualMoonIrradiance();}
float3 CountAtmos(float y,float3 d){++calls.y;return CelestialAtmosphereTransmission(y,d);}
float CountCloud(float3 p,float3 d){++calls.z;return CloudSurfaceTransmittance(p,d);}
float TraceSceneShadow(float3 p,float3 n,float3 d,float l){return visibility;}
RWStructuredBuffer<uint4> Out:register(u0);
'''
entry='''
struct Inputs{float Metallic,Roughness,F0;};
[numthreads(64,1,1)]void Check(uint i:SV_DispatchThreadID){
    int x=int(i%64u)-31,y=int(i/64u)-16;
    float3 worldPosition=float3(x*9.3,y%7<3 ? y*186.+862. : 0.,y*15.);
    float3 N=normalize(float3(x%9-2,(i&1u)?1.:-.33,y%5+1));
    float3 V=normalize(float3(.33+x*.003,1.1+y*.043,.42-y*.019));
    float3 albedo=float3((i%11u)*.11f,(i%37u)*.22f,.005f*(i%191u));
    if((i&255u)==12u)albedo=float3(4,2,1)*8192.;
    Inputs surface;surface.Metallic=(i%19u)/18.;surface.Roughness=(i%17u)/16.;surface.F0=(i%13u)/12.;
    float shadowSoftness=(i%11u)/10.;
    g_ShadingModel.Model=i%8u;g_ShadingModel.Strength=(float)(i%32u)/31.;
    visibility=Mode.x==0?0:(Mode.x==1?1:float(i%7u)/6.);
    float3 pbrDirectLight=float3(0.2f,0.333f,1.25f)*float(i%13u);calls=0;
'''
end=''' Out[2*i]=uint4(asuint(pbrDirectLight),0u); Out[2*i+1]=calls; }'''
def test_surface_moon_source():
    with tempfile.TemporaryDirectory(prefix='surface-moon-') as tmp:
        wd=Path(tmp)
        def run(*args):
            subprocess.run(list(map(str,args)),cwd=wd,check=True)
        surface=(SH/'SurfaceLighting.hlsli').read_text()
        guard='    float3 rawMoonIrradiance = 0.0f;\n#ifdef SHADER_RAYTRACING\n    // With no TLAS-backed moon visibility source, the moon is a sky disc only.\n    [branch] if (SceneRayFlags.y > .5f && SceneRayFlags.z > .5f)\n    {\n        rawMoonIrradiance = VirtualMoonIrradiance();\n    }\n#endif\n'
        assert surface.count(guard)==1
        vis=fun(surface,'float VirtualMoonSurfaceVisibility(')
        assert 'if (SceneRayFlags.y > .5f && SceneRayFlags.z > .5f)' in vis and 'return 0;' in vis
        for variant,s in [('old',surface.replace(guard,'    float3 rawMoonIrradiance = VirtualMoonIrradiance();\n')),('new',surface)]:
         code=s[s.index('    float3 rawMoonIrradiance ='):s.index('    if (opaqueReceiver && Flags.w > 0.0f && HdrFlags.w > 0.5f)',s.index('    float3 rawMoonIrradiance ='))]
         vis=fun(s,'float VirtualMoonSurfaceVisibility(')
         brdf=s[s.index('static const uint kShadingStandard'):s.index('// ---------------------------------------------------------------------------------------------\n// 矩形面光源')]
         for rt in [0,1]:
          for count in [0,1]:
           bc=code
           if count:
            for a,b in [('VirtualMoonIrradiance()', 'CountMoon()'),('CelestialAtmosphereTransmission(worldPosition.y, moonDirection)','CountAtmos(worldPosition.y,moonDirection)'),('CloudSurfaceTransmittance(worldPosition, moonDirection)','CountCloud(worldPosition, moonDirection)'),('moonRadiance *= VirtualMoonSurfaceVisibility','++calls.w; moonRadiance *= VirtualMoonSurfaceVisibility')]:assert a in bc;bc=bc.replace(a,b)
           (wd/'entry.hlsl').write_text(pre+fun((SH/'common.hlsl').read_text(),'float3 SafeNormalizeCommon(')+brdf+vis+entry+bc+end)
           binds=[]
           for reg,b in [('b9',0),('b13',1),('t31',2),('t32',3),('s3',4),('u0',5)]:binds+=['-fvk-bind-register',reg,'0',str(b),'0']
           if rt and not count:
            # If a visibility source exists, specializing its uniform flags must yield the
            # identical native instruction stream, not just close answers on sample pixels.
            active_source=(wd/'entry.hlsl').read_text().replace('AtmosphereParams0,SceneRayFlags,QualityFlags','AtmosphereParams0,IgnoredSceneRayFlags,QualityFlags').replace('static float visibility;','static float visibility;static const float4 SceneRayFlags=float4(0,1,1,0);')
            (wd/'enabled.hlsl').write_text(active_source)
            run(os.environ.get('DXC','dxc'),'-I',SH,'-DSHADER_RAYTRACING=1','-T','cs_6_5','-E','Check','-O3','-WX','-Ges','-HV','2018','enabled.hlsl','-Fo',variant+'-enabled.dxil')
           run(os.environ.get('DXC','dxc'),'-I',SH,'-T','cs_6_5','-E','Check','-O3','-WX','-Ges','-HV','2018','-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',*(['-DSHADER_RAYTRACING=1'] if rt else []),*binds,'entry.hlsl','-Fo',f'{variant}{rt}{count}.spv')
        assert (wd/'old-enabled.dxil').read_bytes()==(wd/'new-enabled.dxil').read_bytes(), 'enabled provider instructions changed'
        h=(TOOL/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0].replace('class Harness {','struct Harness {')
        for a,b in [('binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;', 'binding<2?VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER:binding<4?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:binding==4?VK_DESCRIPTOR_TYPE_SAMPLER:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;'),('{{Kind(0), 1}, {Kind(1), 6}}','{{Kind(0),2},{Kind(2),2},{Kind(4),1},{Kind(5),2}}'),('dp.poolSizeCount = 2;','dp.poolSizeCount = 4;')]:
         assert a in h,a;h=h.replace(a,b)
        (wd/'harness.inc').write_text(h)
        image=(TOOL/'lens_upsample_tile_vulkan.cpp').read_text();image=image[image.index('struct Input {'):image.index('int main()')]
        for a,b in [('bool single,F sample','U depth,F sample'),('VkFormat fmt=single ? VK_FORMAT_R32_SFLOAT : VK_FORMAT_R32G32B32A32_SFLOAT;','VkFormat fmt=VK_FORMAT_R32_SFLOAT;'),('VK_IMAGE_TYPE_2D','VK_IMAGE_TYPE_3D'),('VK_IMAGE_VIEW_TYPE_2D','VK_IMAGE_VIEW_TYPE_3D'),('ci.extent={w,ht,1}','ci.extent={w,ht,depth}'),('single?4:16','4'),('for(U y=0;y<ht;++y)','for(U z=0;z<depth;++z)for(U y=0;y<ht;++y)'),('sample(x,y)','sample(x,y,z)'),('layout.offset+y*layout.rowPitch','layout.offset+z*layout.depthPitch+y*layout.rowPitch')]:
         assert a in image;image=image.replace(a,b)
        (wd/'image.inc').write_text(image)
        run(os.environ.get('CXX','c++'),'-O2','-std=c++17','-Wall','-Wextra','-Werror','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+str(wd),TOOL/'surface_moon_source_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')

if __name__=='__main__':
    test_surface_moon_source()
