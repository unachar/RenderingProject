"""Temporal cache attribution, Linux / DXC / CPU Vulkan.
Run: DXC=dxc VULKAN_INCLUDE=/usr/include python3 tools/test_sun_grid_temporal.py
Real PrepareSunVolume + DispatchSunVolume, writer and shaft column reconstruction.
Only the camera interface, controlled two-layer density and texture resource operations
are staged. R16F stores, logical padded sample addresses and Z interpolation use
buffer-backed shader operations. The direct term is the analytic reference, not a marched fallback.
Static-cloud recenter controls evaluate every distinct old/new X/Z/width
combination at the same receivers. A world-block anchor is an offline A/B:
it uses the same writer, storage and reader, not a production policy.
Not a native GPU frame, fog integral or FPS test.
"""
import os
from pathlib import Path
import re
import subprocess
import tempfile
from test_heightfog_cloud_measure import function

ROOT = Path(__file__).resolve().parents[1]
SHADERS = ROOT / 'shader/hlsl'
CLOUD = ROOT / 'source/rendering/cloud'
TOOLS = ROOT / 'tools'


def section(s, begin, end):
    i = s.index(begin)
    return s[i:s.index(end, i)]


def host():
    source = (CLOUD / 'cloudrenderer.cpp').read_text(encoding='utf-8-sig')
    # Reuse the existing D3D recording test doubles (the command list records the
    # actual group counts, not merely the expected host update mode).
    scaffold = (TOOLS / 'cloud_sun_updates_fixture.cpp.in').read_text().split('@DISPATCH@')[0]
    scaffold = scaffold.replace('@CONSTANTS@', section(source, '    struct LayerConstants', '    struct FrameResources'))
    scaffold = scaffold.replace('@STATE@', section(source, '    constexpr UINT kSunVolumeUpdateFrames',
                                                    '    ComPtr<ID3D12PipelineState> g_RaymarchPso'))
    scaffold = scaffold.replace('struct Ref {', 'struct Ref { explicit operator bool() const {return true;}')
    scaffold = scaffold.replace('blocks = x * y;', 'blocks = x * y; gx=x; gy=y;').replace('blocks{};', 'blocks{}, gx{}, gy{};')
    return scaffold + """
#include <cfloat>
CloudSettings g_Settings;
bool g_GaussianActive = false;
struct XMFLOAT3 { float x,y,z; };
struct XMMATRIX { XMFLOAT3 r[4]; };
XMFLOAT3 eye{}, direction{};
XMMATRIX XMMatrixIdentity(){ return {}; }
namespace Camera {
    int GetCameraEntity(){return 0;}
    void GetCameraMatrices(int,XMMATRIX& view,XMMATRIX&){view.r[3]={-eye.x,-eye.y,-eye.z};}
}
XMMATRIX XMMatrixInverse(void*, XMMATRIX view){auto& p=view.r[3];p={-p.x,-p.y,-p.z};return view;}
void XMStoreFloat3(XMFLOAT3* p,XMFLOAT3 v){*p=v;}
namespace AtmosphereLut { XMFLOAT3 ResolveSkySunDirection(){return direction;} }
""" + section(source, '    SunVolumeMotion MakeSunVolumeMotion(', '    void FillSimulationConstants')


def shader():
    med = (SHADERS/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    writer = (SHADERS/'CloudSunVolumeCS.hlsl').read_text(encoding='utf-8-sig')
    writer = writer[writer.index('[numthreads'):]
    # Flatten host dispatch into X only for the shared 1D Vulkan harness, feeding
    # the original 8x8 group and lane coordinates to the unchanged row formula.
    writer = writer.replace('void main(uint3 groupId : SV_GroupID, uint3 groupThread : SV_GroupThreadID)',
                            'void Write(uint3 gid : SV_GroupID, uint3 groupThread : SV_GroupThreadID)')
    writer = writer.replace('    const uint2 id =', '    uint3 groupId=uint3(gid.x%Work.w,gid.x/Work.w,0);\n    const uint2 id =')
    writer, n = re.subn(r'SunDepth\[uint3\(id.xy, ([^\)]+)\)\] = ([^;]+);',
                        r'Save(id.xy, \1, \2);', writer)
    assert n == 2
    col = function(med, 'float CloudShaftColumnVisibility(')
    col = col.replace('CloudSunVolume.GetDimensions(w, h, d);','w=512;h=512;d=49;')
    col = col.replace('CloudSunVolume.SampleLevel(CloudWrap, ', 'Read(')
    assert col.count('Read(') == 4
    return '''cbuffer Params : register(b0) {
    float4 CloudSunGrid, CloudSunLight, CloudSunSampling, Wind, L0, L1, Eye;
    uint4 Work; // row stride, phase, cache slot, groups X
    uint4 Tag;  // unique frame, field id
};
RWStructuredBuffer<uint> Depth : register(u1);
RWStructuredBuffer<uint> Stamp : register(u2);
RWStructuredBuffer<float4> Result : register(u3);
struct CloudLayerParameters { float4 Layer,Shape,Wind; };
static const float4 CloudSimulation=0, CloudTemporal=1, CloudShape=float4(0,0,0,.12);
static const uint4 CloudQuality=uint4(0,0,0,2);
static float CloudSampleFootprint;
#define RowStride Work.x
#define RowPhase Work.y
uint N(){return uint(CloudSunSampling.x);}
uint Index(uint2 xy,uint z){return xy.x+N()*(xy.y+N()*(z+Work.z*(1+uint(CloudSunSampling.y))));}
void Save(uint2 xy,uint z,float tau){
    Depth[Index(xy,z)]=f32tof16(tau);
    if(z==0) Stamp[xy.x+N()*(xy.y+N()*Work.z)]=Tag.x;
}
float Read(float3 uvw,float lod){
    uint2 xy=uint2(uvw.xy*512); // always invoked at horizontal texel centres
    float z=clamp(uvw.z*49-.5,0,CloudSunSampling.y);
    float a=f16tof32(Depth[Index(xy,(uint)z)]);
    float b=f16tof32(Depth[Index(xy,min((uint)z+1,(uint)CloudSunSampling.y))]);
    return lerp(a,b,frac(z));
}
CloudLayerParameters GetCloudLayer(uint i){
    CloudLayerParameters l=(CloudLayerParameters)0;l.Layer=i?L1:L0;return l;
}
float DensityAtFoot(float2 foot, uint i){
    float2 q=foot-(i?Wind.zw:Wind.xy);
    // Independent held-out orientation, scale, sun and wind. Both fields remain
    // in world space when only the camera or sun-cache centre changes.
    if(Tag.y!=0) q=float2(.6*q.x+.8*q.y, -.8*q.x+.6*q.y)+float2(7,-13);
    if(i!=0) q=float2(.8*q.x-.6*q.y,.6*q.x+.8*q.y)+float2(13,21);
    float edge=q.x*.09+.7*sin(.13*q.y)+.25*sin(.27*q.x-.07*q.y);
    return (i?.52:.9)*smoothstep(-.28,.28,edge)*(.65+.35*cos(q.y*.08));
}
float CloudRaymarchLayerDensity(float3 p, CloudLayerParameters layer,uint i){
    return DensityAtFoot(p.xz+(L0.x-p.y)*CloudSunLight.xy,i);
}
''' + function(med,'float2 ClipCloudSimulationAxis(') + writer + '\n'.join(
        function(med,s) for s in ['float3 CloudSunGridCoord(', 'float CloudSunGridWeight(',
                                  'float CloudShaftGridConfidence(', 'float CloudSunDepthScale(']) + col + '''
[numthreads(64,1,1)] void Probe(uint3 id:SV_DispatchThreadID){
    uint lane=id.x;
    float2 uv=(float2(lane%64,lane/64)+.5)/float2(64,32);
    float3 p=float3(Eye.x+(uv.x-.5)*112, (lane%3==0)?8:((lane%3==1)?27:46),
                    Eye.z+(uv.y-.5)*76);
    if(Tag.y==2){
        // Low-angle light: aim the receiver rectangle down the same sun line
        // as the moving eye. Include wider projected receivers to cross the
        // fully cached / mixed / direct region on both independent axes.
        p.xz=Eye.xz+(p.y-min(Eye.y,L1.y))*CloudSunLight.xy+(uv-.5)*float2(700,800);
    }
    float2 foot=p.xz+(L0.x-p.y)*CloudSunLight.xy;
    float exactTau=(max(0,L0.y-max(p.y,L0.x))*DensityAtFoot(foot,0)
                   +max(0,L1.y-max(p.y,L1.x))*DensityAtFoot(foot,1))
                   *length(float3(CloudSunLight.xy,1))*CloudShape.w;
    float exact=exp(-exactTau);
    float3 c=CloudSunGridCoord(p);
    float spacing=CloudSunLight.z/(N()*14); // controlled feature width in world units
    float w=CloudShaftGridConfidence(c.xy,spacing);
    // Measure the otherwise unused column even at weight 0. Needed to
    // decompose transitions between fully direct and mixed receivers.
    // This diagnostic read does not change what the production path draws.
    float grid=CloudShaftColumnVisibility(c,spacing,w);
    Result[lane]=float4(lerp(exact,grid,w),exact,w,grid);
    // Record the actual projected world receiver, without reconstructing the
    // shader's low-sun/altitude path a second time on the host.
    Result[64*32+lane]=float4(foot,0,0);
}
'''


def test_temporal_grid():
    with tempfile.TemporaryDirectory(prefix='shaft-temporal-') as d:
        p=Path(d)
        (p/'host.inc').write_text(host())
        (p/'harness.inc').write_text((TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0])
        (p/'temporal.hlsl').write_text(shader())
        for entry in ('Write','Probe'):
            subprocess.run([os.getenv('DXC','dxc'),'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                            '-T','cs_6_0','-E',entry,'-HV','2021','-WX','-Ges','-O3',
                            'temporal.hlsl','-Fo',entry+'.spv'],cwd=p,check=True)
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+str(p),'-I'+str(CLOUD),
                        '-I'+str(ROOT/'source'),'-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        TOOLS/'sun_grid_temporal_fixture.cpp','-l:libvulkan.so.1','-o',p/'run'],check=True)
        subprocess.run([p/'run'],cwd=p,check=True)


if __name__=='__main__':
    test_temporal_grid()
