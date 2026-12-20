"""Native sampled 3D sun-cache test on a CPU Vulkan ICD. See the fixture for the scene and metrics.
DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include python3 tools/test_heightfog_multilayer_edge.py
--baseline-ref compares the pinned fog, cloud helpers and sampling header to current on identical inputs.
--strict-quality enforces the original .25 peak-error goal and the paired acceptance gates when a baseline is given.
Four independently sampled scenes: strong, weak, empty and a held-out 90-degree rotation.
The strict .25 peak gate is for the original strong scene; rotated errors are also always reported.
No RTX timing, scene-history/TAA, production noise or amortized texture updates are implied.
"""
from pathlib import Path
import argparse
from array import array
from math import sqrt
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
static bool coarseColumn;
static float qaSpacing;
// Classify real texture reads using the old physical criterion, independently of the
// production filter. A grid-only ray can still touch a poorly resolved warped cell.
void classifyFootprint(float2 uv,float spacing){
    float2 d=max(1-2*abs(uv-.5),1e-5);
    float2 f=spacing/(d*d);
    coarseColumn=coarseColumn || max(f.x,f.y)>.5;
}
bool CloudUsesGaussian(){ return false; }
float CloudShaftFeatureWidth(){return 64;}
float2 CloudHeightBounds(){return grid.zw;}
float shape(float2 v){float t=saturate(1-dot(v,v));return t*t*(3-2*t);}
float opticalAt(float2 foot,float y){
    if(frameSize.z==3)foot=float2(foot.y-14,29-foot.x);
    float a=shape((foot-float2(-16,0))/float2(106,72));
    float2 d=foot-float2(44,96);
    float b=shape(float2(.8*d.x+.6*d.y,-.6*d.x+.8*d.y)/float2(62,111));
    float strength=frameSize.z==1 ? (1.0/64.0) : frameSize.z==2 ? 0.0 : 1.0;
    return strength*(4*a*saturate((64-y)/34)+3*b*saturate((145-y)/49));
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
    directCalls=gridCalls=partialTaps=0; coarseColumn=false; qaSpacing=0;
    float segmentT=exp(-HeightFogOpticalDepth(start.y,start.y+delta.y,dist));
    float v=HeightFogCloudVisibility(start,delta/dist,dist,normalize(float3(light.x,1,light.y)),segmentT);
    Out[pix]=float4(v,directCalls,gridCalls,partialTaps+(coarseColumn?16:0));
}
"""


def source(sky,medium,height):
    pieces=[SETUP,function(height,'float HeightFogOpticalDepth('),'#include "HeightFogShadowSampling.hlsli"']
    pieces.extend(function(medium, key) for key in ('float CloudSunDepthScale(', 'bool CloudSunGridMatches(',
                  'float3 CloudSunGridCoord(', 'float CloudSunGridWeight('))
    conf=function(medium,'float CloudShaftGridConfidence(')
    # Intercept the actual column evaluation, not the shader's final lerp. Even in the
    # analytic-column control, derive confidence from the SAME four real texture reads.
    if 'CloudShaftColumnVisibility(coord,' in sky:
        import re
        match=re.search(r'float CloudShaftColumnVisibility\(float3 \w+,\s*float \w+,\s*inout float \w+\)', medium)
        if not match:
            raise ValueError('Expected the sampled column helper with inout grid confidence')
        col=function(medium,match.group(0))
        pieces += [conf, col.replace('CloudShaftColumnVisibility(', 'ActualColumn(', 1),
                   'float CloudShaftColumnVisibility(float3 c,float s,inout float w){++gridCalls;classifyFootprint(c.xy,s); '
                   'float sampled=ActualColumn(c,s,w); partialTaps+=(w>0 && w<1);return eye.w==0 ? sampled : exactColumn(c);}']
    else:
        col=function(medium,'float CloudShaftColumnVisibility(float3 coord)')
        pieces += [conf.replace('CloudShaftGridConfidence(', 'ActualConfidence(',1),
                   'float CloudShaftGridConfidence(float2 uv,float s){qaSpacing=s;float w=ActualConfidence(uv,s);partialTaps+=(w>0 && w<1);return w;}',
                   col.replace('CloudShaftColumnVisibility(', 'ActualColumn(',1),
                   'float CloudShaftColumnVisibility(float3 c){++gridCalls;classifyFootprint(c.xy,qaSpacing);return eye.w==0 ? ActualColumn(c) : exactColumn(c);}']
    pieces += [medium[medium.index('struct CloudShaftPath'):medium.index('#endif',medium.index('float CloudShaftTraceVisibility('))],
               sky[sky.index('// 雲の手前の霧'):sky.index('// シーンの影を追わない')], MAIN]
    return '\n'.join(pieces)


def compare(before, after, strict):
    # File order: material regime, cache center, fog profile, ray. Records carry visibility,
    # independent reference and exact integer direct/grid counts (all exactly representable).
    def require(condition, why):
        if not condition:
            raise ValueError(why)

    def read(path):
        data=array('d')
        with path.open('rb') as f:
            data.frombytes(f.read())
        require(len(data)==4*4*3*64*12*5, 'incomplete fixture readback')
        return data

    old, new=read(before), read(after)
    size=len(old)//4
    for i,name in enumerate(('strong','weak','empty','rotated')):
        a,b=i*size,(i+1)*size
        v0,r0,d0,g0,coarse0=(old[a+j:b:5] for j in range(5))
        v1,r1,d1,g1,coarse1=(new[a+j:b:5] for j in range(5))
        require(r0==r1, 'A/B reference inputs differ')

        def errors(v):
            err=[abs(x-r) for x,r in zip(v,r0)]
            return sqrt(sum(x*x for x in err)/len(err)),max(err)
        rms0,peak0=errors(v0)
        rms1,peak1=errors(v1)
        delta=max(abs(x-y) for x,y in zip(v1,v0))
        direct0,direct1=int(sum(d0)),int(sum(d1))
        grid0,grid1=int(sum(g0)),int(sum(g1))
        pure=[k for k in range(len(v0)) if d0[k]==0 or g0[k]==0]
        cheap=[k for k in pure if not coarse0[k]]
        cost_changed=sum(d0[k]!=d1[k] or g0[k]!=g1[k] for k in pure)
        cheap_changed=sum(v0[k]!=v1[k] for k in cheap)
        print(f'paired {name}: direct {direct0}->{direct1}, grid {grid0}->{grid1}; '
              f'RMS {rms0:.6f}->{rms1:.6f}, peak {peak0:.6f}->{peak1:.6f}, max |A-B| {delta:.6f}; '
              f'pure-path cost changes {cost_changed}/{len(pure)}, resolved/off-grid color changes {cheap_changed}/{len(cheap)}',flush=True)
        if not strict:
            continue
        # Count work across the whole workload, not just max per pixel. A resolved column
        # or fully direct off-grid ray has no mixed edge to fix and must be unchanged.
        require(direct1<=direct0 and grid1<=grid0, f'{name}: total sampled work grew')
        require(coarse0==coarse1 and pure and not cost_changed, f'{name}: pure-path lookup budget changed')
        require(cheap and not cheap_changed, f'{name}: well-resolved/off-grid path is no longer a no-op')
        require(rms1<=rms0+.0005 and peak1<=peak0+.0005, f'{name}: shadow quality regressed')
        if name in ('weak','empty'):
            require(all(n<=o for n,o in zip(d1,d0)), f'{name}: added direct work on a control path')
        if name=='empty':
            require(v0==v1, 'flat, empty cloud should be a visibility no-op')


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
        peak_missed=False
        for rev in ([args.baseline_ref] if args.baseline_ref else []) + [None]:
            def shader(name):
                return (subprocess.check_output(['git','show',rev+':shader/hlsl/'+name],cwd=ROOT).decode('utf-8-sig')
                        if rev else (INC/name).read_text(encoding='utf-8-sig'))
            (p/'HeightFogShadowSampling.hlsli').write_text(shader('HeightFogShadowSampling.hlsli'))
            (p/'probe.hlsl').write_text(source(shader('HeightFogSky.hlsli'),shader('CloudMedium.hlsli'),shader('HeightFog.hlsli')))
            subprocess.run([os.getenv('DXC','dxc'),'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                            '-fvk-t-shift','1','0','-fvk-s-shift','2','0','-fvk-u-shift','4','0','-T','cs_6_0',
                            '-E','main','-HV','2021','-O3','-WX','-Ges','-I',str(INC),'probe.hlsl','-Fo','test.spv'],
                           cwd=p,check=True)
            result=subprocess.run([str(p/'run'),'test.spv',rev or 'current',
                            'strict' if args.strict_quality else 'report','before.bin' if rev else 'after.bin'],cwd=p,
                           env={**os.environ,'XDG_CACHE_HOME':str(p/'cache')})

            if not rev and args.strict_quality and result.returncode==2:
                peak_missed=True
            else:
                result.check_returncode()
        if args.baseline_ref:
            compare(p/'before.bin',p/'after.bin',args.strict_quality)
        if peak_missed:
            raise SystemExit('Strict primary-scene .25 peak target not met')

if __name__=='__main__':
    main()
