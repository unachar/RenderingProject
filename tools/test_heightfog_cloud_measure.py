"""Software Vulkan: the actual cloud visibility integral against a moving, world-space shadow edge.
Only the final cloud column/grid inputs are controlled. For a before/after run, supply --baseline-ref.
DXC, VULKAN_INCLUDE, VK_DRIVER_FILES and the Vulkan loader must be available.
"""
import argparse
import array
import math
import os
from pathlib import Path
import subprocess
import tempfile

from test_shaft_tail_transport import column
ROOT = Path(__file__).resolve().parents[1]
DIR = ROOT / 'shader/hlsl'
# y0,y1,L,H,sigma. Uniform thin/dense, near-horizontal, rising/descending, cross base, and extreme opacity.
PROFILES = [(-5,-5,1000,80,1.e-8), (-5,-5,1000,80,.001), (2,2.001,1000,80,.128),
            (0,500,1600,100,.012), (500,0,1600,100,.025), (400,-45,1800,70,.07),
            (-120,250,1600,45,.07), (2,0,30000,40,3.912), (2000,0,2500,20,.055), (-2,-2,1000,90,.0025), (30,165,900,90,.005),
            (160,0,800,80,.007), (-35,20,900,110,.0025)]
N = 256
MODES=9
SETUP = r"""
static float4 HeightFogParams0, CloudSunSampling;
static const float4 CloudShape=1, CloudTrace=1, CloudTemporal=1, CloudSunLight=1;
static uint mode, directCalls, gridCalls;
static float physicalEdge, topY, xExtent;
static float4 CloudSunGrid;
static const uint4 CloudQuality=uint4(64,8,0,1);
static const float CloudSolarRadius=.00465;
float2 CloudHeightBounds() {return float2(-1000,topY);}
float CloudSunDepthScale() {return 1;}
bool CloudSunGridMatches(float3 sun) {return mode!=0;}
float CloudShaftFeatureWidth(){return 1;}
float Visibility(float x) {return x>=physicalEdge ? 1:0;}
float3 CloudSunGridCoord(float3 p){return p;}
float CloudShaftGridConfidence(float2 uv,float spacing){
    if(mode==1 || mode==5) return 0;
    if(mode==2 || mode==6 || mode==8) return 1;
    if(mode==3) return .5;
    return saturate(uv.x / xExtent * 8.0-.2);
}
float CloudShaftColumnVisibility(float3 p){++gridCalls;return Visibility(p.x);}
float CloudShaftColumnVisibility(float3 p, float s, inout float w){++gridCalls;return Visibility(p.x);}
float CloudMarchOpticalDepth(float3 p,float3 sun,float extent,float radius) {
    ++directCalls; return Visibility(p.x)==0 ? 80.0f:0.0f;
}
"""
def function(src, signature):
    a=src.index(signature)
    return src[a:src.index('\n}',a)+2]
def number(v): return format(v, '.12e') + 'f'
def cases():
    cuts=[]; refs=[]
    for c in PROFILES:
        y0,y1,L,H,density=c
        tau=column(*c,1); m=-math.expm1(-tau)
        for j in range(N):
            # Uniformly sweep the shadow boundary in visible mass, including the very near field in dense fog.
            u=j/(N-1)
            lo,hi=0.,1.
            for _ in range(53):
                mid=(lo+hi)/2
                if -math.expm1(-column(*c,mid))/m < u: lo=mid
                else: hi=mid
            cut=(lo+hi)/2 if j not in (0,N-1) else float(j==N-1)
            cuts.append(cut*math.sqrt(L*L-(y1-y0)**2))
            top=(y0+y1)/2
            if y1 > y0: hiddenLo,hiddenHi=0.,min(.5,cut)
            elif y1 < y0: hiddenLo,hiddenHi=.5,max(cut,.5)
            else: hiddenLo,hiddenHi=0.,0.
            refs.append((1-u, 1-(math.exp(-column(*c,hiddenLo))-math.exp(-column(*c,hiddenHi)))/m))
    return cuts,refs

def run(src, path, label, cuts):
    height=(DIR/'HeightFog.hlsli').read_text(encoding='utf-8-sig')
    medium=(DIR/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    cloud=medium[medium.index('struct CloudShaftPath'):medium.index('#endif',medium.index('float CloudShaftTraceVisibility('))]
    # Block includes local helpers when present. The measure include is idempotent.
    funcs=src[src.index('// 雲の手前の霧'):src.index('// シーンの影を追わない')]
    profiles=''.join(f'if (k=={i}u) {{ y0={number(y0)}; y1={number(y1)}; L={number(L)}; HeightFogParams0=float4(1,{number(sigma)},0,{number(H)}); }}\n'
                     for i,(y0,y1,L,H,sigma) in enumerate(PROFILES))
    shader=SETUP+function(height,'float HeightFogOpticalDepth(')+'\n#include "HeightFogShadowSampling.hlsli"\n'+cloud+'\n'+funcs+r"""
StructuredBuffer<float> Edges : register(t0);
RWStructuredBuffer<uint4> Results : register(u0);
[numthreads(64,1,1)] void main(uint3 tid:SV_DispatchThreadID){
    uint q=tid.x % INPUTS, k=q/256;
    mode=tid.x/INPUTS;
    float y0=0,y1=0,L=1;
""".replace('INPUTS',str(len(cuts))+'u')+profiles+r"""
    xExtent=sqrt(L*L-(y1-y0)*(y1-y0));
    topY= mode>=7 ? (y0+y1)*.5 : 4000;
    CloudSunGrid=float4(0,0,-2000,topY); CloudSunSampling=float4(128,24,mode==5||mode==6?36:40,0);
    physicalEdge=Edges[q]; directCalls=0; gridCalls=0;
    float t=exp(-HeightFogOpticalDepth(y0,y1,L));
    float v=HeightFogCloudVisibility(float3(0,y0,0),float3(xExtent/L,(y1-y0)/L,0),L,float3(0,1,0),t);
    Results[tid.x]=uint4(asuint(v),directCalls,gridCalls,0);
}
"""
    (path/'probe.hlsl').write_text(shader)
    def cmd(args):subprocess.run(args,cwd=path,check=True,env={**os.environ,'XDG_CACHE_HOME':str(path/'cache')})
    cmd([os.environ.get('DXC','dxc'),'-E','main','-T','cs_6_0','-HV','2021','-O3','-WX','-spirv','-fspv-target-env=vulkan1.2',
        '-fvk-bind-register','u0','0','4','0','-fvk-bind-register','t0','0','1','0','-I',str(DIR),'probe.hlsl','-Fo','test.spv'])
    cmd([str(path/'run')]); data=array.array('I'); data.frombytes((path/'result.bin').read_bytes())
    return data

def main():
    parser=argparse.ArgumentParser();parser.add_argument('--baseline-ref');args=parser.parse_args()
    cuts,refs=cases(); n=len(cuts)*MODES
    harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text(encoding='utf-8-sig').split('int main() {')[0]
    src=(DIR/'HeightFogSky.hlsli').read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory(prefix='heightfog-columns-') as temp:
        p=Path(temp); (p/'harness.inc').write_text(harness)
        array.array('f',cuts).tofile((p/'edges.bin').open('wb'))
        (p/'run.cpp').write_text(r'''#include "harness.inc"
int main(){Harness h; h.Init(); Buffer in,out; h.Alloc(in,INPUT*4); h.Bind(1,in); h.Alloc(out,TOTAL*16); h.Bind(4,out);
std::ifstream f("edges.bin",std::ios::binary);f.read(reinterpret_cast<char*>(in.data),INPUT*4);Require(f.good(),"edges");
auto shader=h.Compile("test.spv","main"); h.Dispatch({{shader,TOTAL/64}}); std::ofstream o("result.bin",std::ios::binary);
o.write(reinterpret_cast<const char*>(out.data),TOTAL*16);Require(o.good(),"visibility");}
'''.replace('INPUT',str(len(cuts))).replace('TOTAL',str(n)))
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        '-I'+str(ROOT/'source'),'run.cpp','-l:libvulkan.so.1','-o','run'],cwd=p,check=True)
        versions=[]
        if args.baseline_ref:
            versions.append(('old',subprocess.check_output(['git','show',args.baseline_ref+':shader/hlsl/HeightFogSky.hlsli'],cwd=ROOT).decode('utf-8-sig')))
        versions.append(('new',src))
        baseline = {}
        for label,s in versions:
            data=run(s,p,label,cuts)
            for mode in range(MODES):
                errs=[]; jumps=[]; counts=[]; grids=[]
                for q in range(len(cuts)):
                    j=(mode*len(cuts)+q)*4
                    v=array.array('f',array.array('I',[data[j]]).tobytes())[0]; ref=refs[q][mode>=7]
                    assert 0<=v<=1.000002,(label,mode,q,v)
                    errs.append(v-ref); counts.append(data[j+1]);grids.append(data[j+2])
                    if q%N: jumps.append(abs(errs[-1]-errs[-2]))
                rms=math.sqrt(sum(x*x for x in errs)/len(errs));peak=max(map(abs,errs)); jump=max(jumps)
                print(label,mode,'RMS, max edge error, max motion error:',*(f'{v:.6f}' for v in (rms,peak,jump)), 'direct/grid max:',max(counts),max(grids))
                assert max(counts)<=8 and max(grids)<=10
                # A hard moving edge is never exact with eight queries. In optically thick
                # reference cases the maximum one-cell error should be below .08 (.13 if a
                # second discontinuity is introduced by crossing the cloud top).
                thick=errs[2*N:9*N]
                thick_rms=math.sqrt(sum(x*x for x in thick)/len(thick))
                if label=='old':
                    baseline[mode]=(rms,thick_rms)
                if label=='new':
                    assert max(map(abs,thick)) < (.13 if mode>=7 else .078)
                    assert peak<.25 and rms<.07 and jump<.30,(mode,rms,peak,jump)
                    if mode in baseline:
                        assert rms<baseline[mode][0] and thick_rms<baseline[mode][1]*.25
                    if mode in (0,1,5):assert max(counts)==8 and max(grids)==0
                    if mode in (2,6):assert max(counts)==0 and max(grids)==(10 if mode==2 else 9)

if __name__=='__main__':main()
