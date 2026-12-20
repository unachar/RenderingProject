"""Run the production sun-volume writer's quadrature and boundary writes on Vulkan.

Coordinates, clipping, layer overlap, row phasing and optical accumulation are live.
Supply controlled finite extinction so exact saturation, grazing and transparent columns
all occur. Compare every written boundary (and padded/unwritten sentinels) to the old
writer. Counts refer to shader operations, not device timing or production frame rate.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / 'shader/hlsl'
OLD_TAIL = """
    float tau = 0;
    SunDepth[uint3(id.xy, 0)] = 0;
    [loop] for (uint slice = 0; slice < slices; ++slice)
    {
        float upper = min(column.y, CloudSunGrid.w - dy * slice);
        float lower = max(column.x, CloudSunGrid.w - dy * (slice + 1));
        [loop] for (uint index = 0; index < layerCount; ++index)
        {
            CloudLayerParameters layer = GetCloudLayer(index);
            float lo = max(lower, layer.Layer.x);
            float hi = min(upper, layer.Layer.y);
            if (hi > lo && layer.Layer.z > 0 && layer.Layer.w > 0)
            {
                float bins = clamp(distancePerHeight * 0.25, 1.0, 6.0);
                float previous = lo;
                [loop] for (uint j = 0; j < (uint)ceil(bins); ++j)
                {
                    float next = lerp(lo, hi, min((j + 1) / bins, 1.0));
                    float y = (previous + next) * 0.5;
                    float2 xz = base + (y - CloudSunGrid.z) * CloudSunLight.xy;
                    float rho = CloudRaymarchLayerDensity(float3(xz.x, y, xz.y), layer, index);
                    tau += rho * (next - previous) * distancePerHeight * CloudShape.w;
                    previous = next;
                }
            }
        }
        if (tau >= 256.0)
            layerCount = 0;
        SunDepth[uint3(id.xy, slice + 1)] = min(tau, 256.0);
    }
}
"""
SETUP = """
cbuffer Input : register(b0) { uint test, RowStride, RowPhase, padding; };
static float4 CloudSunGrid, CloudSunSampling, CloudSunLight, CloudSimulation, CloudShape;
static uint4 CloudQuality;
static float CloudSampleFootprint;
struct CloudLayerParameters { float4 Layer; };
static uint heightSetups, layerReads, densityCalls;
CloudLayerParameters GetCloudLayer(uint index)
{
    ++layerReads;
    CloudLayerParameters l;
    l.Layer = float4(0,48,1,1);
    if(index==1) l.Layer = float4(11.1,11.15,1,1);
    if(index==2) l.Layer = float4(6,40,1,1);
    if(index==3) l.Layer = float4(-5,5,1,1);
    if(test%13==2 && index==0) l.Layer.w=0;
    return l;
}
float CloudRaymarchLayerDensity(float3 p, CloudLayerParameters layer, uint index)
{
    ++densityCalls;
    float v=.31+.69*frac(dot(p,float3(.175,.25,.125))+.21*index+.06*CloudSampleFootprint);
    if(test%8==0) return 0;
    if(test%8==1) return 256;
    return v * ((test%8==3)?5.5 : ((test%8==4)?61.:.015));
}
RWStructuredBuffer<uint> depth : register(u0);
RWStructuredBuffer<uint4> cost : register(u1);
"""
MAIN = """
[numthreads(64,1,1)] void main(uint external : SV_DispatchThreadID)
{
    if(external>=32*32) return;
    uint2 xy=uint2(external%32,external/32);
    CloudQuality.w=(test%3==0)?1:4;
    CloudSunSampling = float4((test%5==1)?29:32, (test%4==0)?8:48,0,0);
    CloudSunGrid = float4((test%3==0)?-182:0,(test%9==1)?36:0,-5,48);
    CloudSunLight = float4((test%3==0)?18:((test%3==1)?.125:-1.5),
                           (test%7==0)?14.75:0,64,1);
    float radius=(test%5==3)?3.25:41.5;
    CloudSimulation = float4(-radius,-radius,1/(2*radius),test%3);
    CloudShape.w=1;
    uint2 group=xy/8, threadIdx=xy%8;
    writeColumn(uint3(group,0),uint3(threadIdx,0));
    cost[external]=uint4(heightSetups,layerReads,densityCalls,0);
}
"""
RUNNER = r'''
#include "harness.inc"
int main() {
    Harness h; h.Init(); Buffer params, out, cost;
    constexpr unsigned cols=1024, words=cols*49, dead=0xcccccccc;
    h.Alloc(params,16);h.Bind(0,params);h.Alloc(out,words*4);h.Bind(3,out);
    h.Alloc(cost,cols*16);h.Bind(4,cost);
    auto old=h.Compile("old.spv","main"), now=h.Compile("now.spv","main");
    uint64_t setups[2]{},reads[2]{},calls[2]{},checked=0,zero=0,sat=0,other=0;
    for(unsigned t=0;t<96;++t){
        unsigned stride=(t%4==0)?4:1, phase=(t/4)%stride,n=(t%5==1)?29:32,slices=(t%4==0)?8:48;
        params.As<U4>()[0]={t,stride,phase,0};
        std::vector<uint32_t> previous;std::vector<U4> oldCosts;
        for (unsigned pass=0;pass<2;++pass) {
            std::fill_n(out.As<uint32_t>(),words,dead);
            h.Dispatch({{pass?now:old,16}});
            auto z=out.As<uint32_t>();auto c=cost.As<U4>();
            if(!pass){previous.assign(z,z+words);oldCosts.assign(c,c+cols);}
            else Require(std::equal(z,z+words,previous.begin()),"sun optical boundary changed");
            for(unsigned i=0;i<cols;++i){
                setups[pass]+=c[i][0]; reads[pass]+=c[i][1];calls[pass]+=c[i][2];
                if(pass) Require(c[i][0]<=oldCosts[i][0] && c[i][1]<=oldCosts[i][1]
                                 && c[i][2]<=oldCosts[i][2],"increased column work");
            }
            if(!pass)continue;
            for(unsigned j=0;j<words;++j){
                unsigned zSlice=j/cols, x=j%32,y=j/32%32;
                bool active=x<n && y<n && zSlice<=slices && (y/8)%stride==phase;
                Require((z[j]!=dead)==active,"row phase/padding or boundary not written");
                if(!active)continue;
                ++checked;
                if(!z[j])++zero;else if(z[j]==0x43800000)++sat;else ++other;
            }
        }
    }
    std::printf("96 dispatches, %llu boundaries (zero %llu/capped %llu/partial %llu), "
                "altitude intervals %llu -> %llu, layer visits %llu -> %llu, density %llu -> %llu\n",
                (unsigned long long)checked,(unsigned long long)zero,(unsigned long long)sat,(unsigned long long)other,
                (unsigned long long)setups[0],(unsigned long long)setups[1],(unsigned long long)reads[0],
                (unsigned long long)reads[1],(unsigned long long)calls[0],(unsigned long long)calls[1]);
    Require(setups[1]<setups[0] && reads[1]<reads[0] && zero && sat && other,"no proved clipped/capped savings");
}
'''


def test_sun_volume_column_tail():
    writer = (HLSL/'CloudSunVolumeCS.hlsl').read_text(encoding='utf-8-sig')
    medium = (HLSL/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    clip = medium[medium.index('float2 ClipCloudSimulationAxis('):]
    clip = clip[:clip.index('\n}') + 2]
    entry = writer[writer.index('void main('):].replace('void main(', 'void writeColumn(', 1)
    harness = (ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text()
    dxc = os.environ.get('DXC','dxc')
    with tempfile.TemporaryDirectory(prefix='sun-column-tail-') as tmp:
        p = Path(tmp)
        def run(args):
            subprocess.run(args, cwd=p, check=True)
        run([dxc, '-T','cs_6_0','-E','main','-HV','2018','-WX','-Ges','-O3',
             str(HLSL/'CloudSunVolumeCS.hlsl'),'-Fo','production.dxil'])
        for name,src in [('old',entry[:entry.index('    float tau = 0;')]+OLD_TAIL),('now',entry)]:
            src=src.replace('float upper =', '++heightSetups; float upper =')
            src,n=re.subn(r'SunDepth\[uint3\(id.xy, ([^)]+)\)\] = ([^;]+);',
                          r'depth[id.x+32*id.y+1024*(\1)] = asuint(float(\2));',src)
            assert n>=2 and 'SunDepth[' not in src
            (p/'probe.hlsl').write_text(SETUP+clip+'\n'+src+MAIN)
            run([dxc,'-T','cs_6_0','-E','main','-HV','2018','-WX','-Ges','-O3','-spirv',
                 '-fspv-target-env=vulkan1.2','-fvk-use-dx-layout','-fvk-bind-register','b0','0','0','0',
                 '-fvk-bind-register','u0','0','3','0','-fvk-bind-register','u1','0','4','0',
                 'probe.hlsl','-Fo',name+'.spv'])
        (p/'harness.inc').write_text(harness[:harness.index('int main() {')])
        (p/'run.cpp').write_text(RUNNER)
        run([os.environ.get('CXX','c++'),'-std=c++17','-O2','-I',str(ROOT/'source'),
             '-I',os.environ.get('VULKAN_INCLUDE','/usr/include'),'run.cpp','-l:libvulkan.so.1','-o','run'])
        run([str(p/'run')])


if __name__=='__main__':
    test_sun_volume_column_tail()
