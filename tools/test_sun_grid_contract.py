"""Fold the real sun-volume writer and both cache lookup transforms at actual
column centres. No analytic test cache is substituted for the writer's XY
projection or noise footprint. DXC=/path/to/dxc python3 tools/test_sun_grid_contract.py.
"""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
INC = ROOT / 'shader/hlsl'


def build(cut=None):
    medium = (INC / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    # Stage b9 constants so DXC can fold the real writer/reader pair with known
    # directions and resolutions. All grid functions and rounding remain live.
    cbuffer = re.search(r'cbuffer CloudParameters [^\n]*\n\{(.*?)\n\};', medium, re.S)
    assert cbuffer
    fields = re.sub(r'(?m)^(\s*)(float4x4|float4|uint4|CloudLayerParameters) ', r'\1static \2 ', cbuffer[1])
    medium = medium[:cbuffer.start()] + fields + medium[cbuffer.end():]
    # Intercept the descriptor operation in the optical-depth consumer; inspect
    # its actual unnormalised coordinates incl. active rectangle and depth clamping.
    begin = medium.index('float CloudReadSunDepth(')
    end = medium.index('\n}', begin) + 2
    reader = medium[begin:end]
    reader = reader.replace('CloudSunVolume.GetDimensions(w, h, d);', 'w=512; h=512; d=49;')
    reader = reader.replace('CloudSunVolume.SampleLevel(CloudWrap,', 'recordAddress(')
    assert 'recordAddress(' in reader
    medium = medium[:begin] + reader + medium[end:]
    # Exercise the real early-out in the ordinary (not shaft-specific) lookup.
    # Give the texture depth 0 and the direct fallback depth 1. The mixed result
    # then measures the contribution of direct work independently of its cost.
    begin = medium.index('float CloudSunOpticalDepth(')
    end = medium.index('\n}', begin) + 2
    path = medium[begin:end].replace('CloudMarchOpticalDepth(', 'countDirect(')
    assert 'countDirect(' in path
    medium = medium[:begin] + path + medium[end:]
    writer = (INC / 'CloudSunVolumeCS.hlsl').read_text(encoding='utf-8-sig')
    writer = writer[writer.index('[numthreads'):].replace('void main(', 'void writeColumn(')
    writer = writer.replace('CloudRaymarchLayerDensity(', 'readDensity(').replace('[loop]', '[unroll(1)]')
    writer = re.sub(r'SunDepth\[uint3\([^;]+?\] = [^;]+;', ';', writer)
    common = '''
#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#define CLOUD_SUN_VOLUME_REGISTER t37
static float3 address, sampleAt;
static uint directCount;
float countDirect(float3 p, float3 s, float l, float r){ ++directCount; return 1; }
float recordAddress(float3 p, float lod){ address=p;return 0; }
'''
    setup = '''
static const uint RowStride=1, RowPhase=0;
// Stores in the staged writer are omitted, not dispatched to a synthetic texture.
RWStructuredBuffer<uint4> Results : register(u1);
float readDensity(float3 p, CloudLayerParameters layer, uint index){ sampleAt=p;return 0; }
'''
    code = [common, medium, setup, writer, '''
float3 worldAt(uint2 xy,uint n){
    CloudSunSampling.x=(float)n;
    writeColumn(uint3(xy/8,0),uint3(xy%8,0)); return sampleAt;
}
[numthreads(1,1,1)] void main(){
    CloudLayer=float4(16,48,1,1); CloudQuality=uint4(64,8,0,1);
    CloudSunSampling.y=1; CloudShape.w=1;
    CloudSunGrid=float4(192,-256,16,48);
    CloudSunLight=float4(.75,-.25,1024,1);
''']
    cases = []
    for n in (64, 128, 129, 192, 256, 384, 512):
        # Cross unequal axes; include outermost centres, direct/cached fade,
        # centre cells, and rotated/reflected views. 129 guards odd user settings.
        idx = sorted(set([0, 1, 2, 3, 4, n//24, n//12, n//7, n//4, n//2-1, n//2, n-3, n-2, n-1]))
        for k,i in enumerate(idx):
            for j in (i,n-1-i,idx[(k+5)%len(idx)]):
                case = (n,i,j)
                if case in cases: continue
                row = 3*len(cases); cases.append(case)
                if cut and not cut[0]<=len(cases)-1<cut[1]: continue
                code.append('''{
    const uint n=%d; const uint2 ij=uint2(%d,%d);
    float3 p=worldAt(ij,n); float footprint=CloudSampleFootprint;
    float3 coord=CloudSunGridCoord(p);
    float w=CloudSunGridWeight(coord.xy);
    CloudReadSunDepth(coord);
    Results[%d]=asuint(float4(coord,w)); Results[%d]=asuint(float4(address,footprint));
    // One neighbouring fine-grid centre to either side. 33 is odd: the middle
    // fine centre is exactly the same UV as ij. This numerically differentiates
    // production placement, not a separately hardcoded warp formula.
    const uint m=33; uint2 q=ij*m+(m-1)/2;
    float3 lo=worldAt(q-1,n*m); float3 hi=worldAt(q+1,n*m);
    Results[%d]=asuint(float4((hi.xz-lo.xz)*(.5*m),p.xz));
}''' % (*case,row,row+1,row+2))
    if cut and cut[0] == 0:
        for k,(n,edge,dirx,dirz) in enumerate(edge_cases()):
            # World receiver at the original fully cached / mixed / fully direct
            # boundary, with 0.25-texel margin. Test the true shared path, not
            # shaft-only confidence. May not gain full-cache hits by clamping to
            # the edge column after shortening the producer's world support.
            x = 1024 * (.25*n/edge - .5)
            code.append('''{
    CloudSunSampling.x=%d;
    float3 p=float3(192+%.12f,16,-256+%.12f);
    float3 c=CloudSunGridCoord(p); directCount=0;
    float tau=CloudSunOpticalDepth(p,normalize(float3(.75,1,-.25)),.0093);
    Results[%d]=asuint(float4(tau,(float)directCount,c.xy));
}''' % (n,dirx*x,dirz*x,10000+k))
    code.append('}')
    return '\n'.join(code), cases


def edge_cases():
    return [(n,e,sx,sz) for n in (128,129,192,256,384,512) for e in (.25,2.,3.75)
            for sx,sz in ((1,0),(-1,0),(0,1),(0,-1),(1,-1),(-1,1))]


def test_contract():
    _, cases = build((0,0))
    all_rows = []
    with tempfile.TemporaryDirectory() as tmp:
        p=Path(tmp)
        for offset in range(0,len(cases),16):
            code,_=build((offset,offset+16))
            (p/'probe.hlsl').write_text(code)
            subprocess.run([os.environ.get('DXC','dxc'),'-T','cs_6_0','-E','main','-HV','2021',
                            '-O3','-Ges','-WX','-I',INC,'-Fo',p/'probe.dxil','-Fc',p/'probe.ll',p/'probe.hlsl'],check=True)
            all_rows += re.findall(r'bufferStore.i32\(i32 69, [^\n]*?, i32 (\d+), i32 0, (.*?), i8 15\)', (p/'probe.ll').read_text())
    def floats(s):
        words = map(int,re.findall(r'i32 (-?\d+)',s))
        return tuple(struct.unpack('f',struct.pack('I',v & 0xffffffff))[0] for v in words)
    rows={int(i):floats(s) for i,s in all_rows}
    extra = edge_cases()
    assert set(rows)==set(range(3*len(cases))) | set(range(10000,10000+len(extra))), 'unfolded or missing probes'
    for k,(n,e,sx,sz) in enumerate(extra):
        tau,d,u,v=rows[10000+k]
        if e==.25:
            assert d==1 and abs(tau-1)<2e-6, (n,e,sx,sz,'outer direct',d,tau)
        elif e==3.75:
            assert d==0 and tau==0, (n,e,sx,sz,'extra direct march',d,tau)
            assert min(u,v,1-u,1-v)*n>=.5, (n,e,sx,sz,'outside stored support',u,v)
        else:
            assert d==1 and 0<tau<1, (n,e,sx,sz,'no mixed transition',d,tau)
    max_roundtrip=max_jacobian=0
    for k,(n,i,j) in enumerate(cases):
        u,v,z,w=rows[3*k]; a,b,c,footprint=rows[3*k+1]; dx,dz,x0,z0=rows[3*k+2]
        assert all(math.isfinite(t) for t in (u,v,z,w,dx,dz,x0,z0)), (n,i,j)
        roundtrip=max(abs(n*u-i-.5),abs(n*v-j-.5))
        assert roundtrip<.00025 and abs(z-.5)<1e-6, (n,i,j,'inverse',u,v,z)
        assert max(abs(a*512-i-.5),abs(b*512-j-.5),abs(c*49-1.))<.00025, (n,i,j,'read address',a,b,c)
        assert dx>0 and dz>0 and footprint>0, (n,i,j,'folded axis',dx,dz,footprint)
        jac=abs(footprint/math.sqrt(dx*dz)-1)
        # On an outermost rational-warp centre this finite interval spans
        # 6% of the distance to the asymptote; centred derivative error ~.37%.
        assert jac<.008, (n,i,j,'writer footprint',jac,dx,dz,footprint)
        assert 0<=w<=1,(n,i,j,'invalid lookup weight')
        max_roundtrip=max(max_roundtrip,roundtrip);max_jacobian=max(max_jacobian,jac)
    print(f'PASS: {len(cases)} DXIL-folded production sun columns, padded lookup addresses and local footprint; '
          f'max roundtrip {max_roundtrip:.6g} texel, Jacobian finite-difference error {max_jacobian:.3%}; '
          f'{len(extra)} shared-consumer cache/direct/support checks')


if __name__=='__main__':
    test_contract()
