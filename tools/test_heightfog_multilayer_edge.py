"""Native sampled 3D sun-cache test on a CPU Vulkan ICD. See the fixture for the scene and metrics.
DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include python3 tools/test_heightfog_multilayer_edge.py
--baseline-ref optionally runs the previous fog integrator on the same controlled 3D shadow texture.
--strict-quality additionally enforces the .25 peak-error goal, currently missed at the cache edge.
No RTX timing, scene-history/TAA, production noise or amortized texture updates are implied.
"""
from pathlib import Path
import argparse
import os
import subprocess
import tempfile
from test_heightfog_cloud_measure import function

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / 'shader/hlsl'
SETUP = """
cbuffer Scene : register(b0) {
    float4 grid, light, fog, eye, span;
    uint4 frameSize;
};
Texture3D<float> CloudSunVolume : register(t0);
SamplerState CloudWrap : register(s0);
RWTexture2D<float4> Out : register(u0);
static const uint4 CloudQuality=uint4(64,8,0,2);
static const float4 CloudTrace=float4(1e6,0,1,1), CloudShape=1, CloudTemporal=1;
static const float CloudSolarRadius=.00465;
static const float4 CloudSunSampling=float4(64,24,40,0);
#define CloudSunGrid grid
#define CloudSunLight light
#define HeightFogParams0 fog
static uint directCalls,gridCalls,partialTaps;
bool CloudUsesGaussian(){ return false; }
float CloudShaftFeatureWidth(){return 64;}
float2 CloudHeightBounds(){return grid.zw;}
float shape(float2 v){float t=saturate(1-dot(v,v));return t*t*(3-2*t);}
float opticalAt(float2 foot,float y){
    float a=shape((foot-float2(-16,0))/float2(106,72));
    float2 d=foot-float2(44,96);
    float b=shape(float2(.8*d.x+.6*d.y,-.6*d.x+.8*d.y)/float2(62,111));
    return (4*a*saturate((64-y)/34)+3*b*saturate((145-y)/49));
}
float CloudMarchOpticalDepth(float3 p,float3 sun,float len,float radius){
    ++directCalls;
    return opticalAt(p.xz+(30-p.y)*(sun.xz/sun.y),p.y);
}
float exactColumn(float3 coord){
    float2 v=coord.xy-.5;
    return exp(-opticalAt(grid.xy+v*light.z/(1-2*abs(v)),grid.w-coord.z*(grid.w-grid.z)));
}
"""
MAIN = """
[numthreads(64,1,1)]void main(uint3 tid:SV_DispatchThreadID){
    uint2 pix=uint2(tid.x%frameSize.x,tid.x/frameSize.x);
    if(pix.y>=frameSize.y)return;
    float3 start=eye.xyz+float3(3.5*pix.x,0,(float(pix.y)-5.5)*7.0);
    bool cut=pix.y>=6 && pix.x>=32;
    float3 delta=span.xyz*(cut?.23:1);
    float dist=length(delta);
    directCalls=gridCalls=partialTaps=0;
    float segmentT=exp(-HeightFogOpticalDepth(start.y,start.y+delta.y,dist));
    float v=HeightFogCloudVisibility(start,delta/dist,dist,normalize(float3(light.x,1,light.y)),segmentT);
    Out[pix]=float4(v,directCalls,gridCalls,partialTaps);
}
"""


def source(sky):
    medium=(INC/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    height=(INC/'HeightFog.hlsli').read_text(encoding='utf-8-sig')
    pieces=[SETUP,function(height,'float HeightFogOpticalDepth('),'#include "HeightFogShadowSampling.hlsli"']
    pieces.extend(function(medium, key) for key in ('float CloudSunDepthScale(', 'bool CloudSunGridMatches(',
                  'float3 CloudSunGridCoord(', 'float CloudSunGridWeight('))
    f=function(medium,'float CloudShaftGridConfidence(')
    pieces += [f.replace('CloudShaftGridConfidence(', 'ActualConfidence(', 1),
               'float CloudShaftGridConfidence(float2 uv,float s){float w=ActualConfidence(uv,s);partialTaps+=(w>0 && w<1);return w;}']
    f=function(medium,'float CloudShaftColumnVisibility(')
    pieces += [f.replace('CloudShaftColumnVisibility(', 'ActualColumn(', 1),
               'float CloudShaftColumnVisibility(float3 c){++gridCalls;return eye.w==0 ? ActualColumn(c) : exactColumn(c);}',
               medium[medium.index('struct CloudShaftPath'):medium.index('#endif',medium.index('float CloudShaftTraceVisibility('))],
               sky[sky.index('// 雲の手前の霧'):sky.index('// シーンの影を追わない')], MAIN]
    return '\n'.join(pieces)


def main():
    arg=argparse.ArgumentParser()
    arg.add_argument('--baseline-ref')
    arg.add_argument('--strict-quality', action='store_true')
    args=arg.parse_args()
    with tempfile.TemporaryDirectory(prefix='shaft-caches-') as tmp:
        p=Path(tmp)
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        '-I'+str(ROOT/'source'),str(ROOT/'tools/heightfog_multilayer_edge_fixture.cpp'),
                        '-l:libvulkan.so.1','-o',str(p/'run')],check=True)
        for rev in ([args.baseline_ref] if args.baseline_ref else []) + [None]:
            sky=(subprocess.check_output(['git','show',rev+':shader/hlsl/HeightFogSky.hlsli'],cwd=ROOT).decode('utf-8-sig')
                 if rev else (INC/'HeightFogSky.hlsli').read_text(encoding='utf-8-sig'))
            (p/'probe.hlsl').write_text(source(sky))
            subprocess.run([os.getenv('DXC','dxc'),'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                            '-fvk-t-shift','1','0','-fvk-s-shift','2','0','-fvk-u-shift','4','0','-T','cs_6_0',
                            '-E','main','-HV','2021','-O3','-WX','-Ges','-I',str(INC),'probe.hlsl','-Fo','test.spv'],
                           cwd=p,check=True)
            subprocess.run([str(p/'run'),'test.spv',rev or 'current',
                            'strict' if args.strict_quality else 'report'],cwd=p,check=True,
                           env={**os.environ,'XDG_CACHE_HOME':str(p/'cache')})

if __name__=='__main__':
    main()
