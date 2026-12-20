"""Constant-fold the actual HLSL column filter on a known world-linear field.
Also checks that the confidence changes only for unresolved, varying axes, without
extra column fetches. The Vulkan multilayer fixture measures the end-to-end result.
"""
import math
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

INC = Path(__file__).resolve().parents[1] / 'shader/hlsl'


def inv(u):
    return (u - .5) / (1 - 2 * abs(u - .5))


def linear(x, y):
    return .5 + .012 * inv(x) - .008 * inv(y)


def bilinear(x, y):
    def endpoints(u):
        i = math.floor(u * 32 - .5)
        return (i + .5) / 32, (i + 1.5) / 32, u * 32 - .5 - i
    a, b, fx = endpoints(x)
    c, d, fy = endpoints(y)
    return ((1-fy) * ((1-fx)*linear(a,c) + fx*linear(b,c)) +
            fy * ((1-fx)*linear(a,d) + fx*linear(b,d)))


def test_columns():
    medium=(INC/'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    i=medium.index('float CloudShaftColumnVisibility(')
    extracted=medium[i:medium.index('\n}',i)+2]
    # Replace only the descriptor reads; interpolation and confidence are the actual code.
    extracted=extracted.replace('CloudSunVolume.GetDimensions','dimensions')
    extracted=extracted.replace('CloudSunVolume.SampleLevel(CloudWrap, ','depthAt(')
    code=['''
static const float4 CloudTemporal=1, CloudSunSampling=float4(32,24,0,0);
static uint mode,calls;
void dimensions(out uint x,out uint y,out uint z){x=64;y=64;z=31;}
float CloudSunDepthScale(){return 1;}
float depthAt(float3 p,float lod){
    ++calls;
    float2 uv=p.xy*2;
    float2 s=(uv-.5)/(1-2*abs(uv-.5));
    if(mode==0)return -log(.5+.012*s.x-.008*s.y);
    if(mode==1)return -log(.25);
    if(mode==2)return (floor(uv.x*32)>=5)?0:2;
    if(mode==3)return (floor(uv.y*32)>=17)?0:2;
    // Analytic linear-sampler response for optical depth. A clear-to-saturated step on the
    // fine axis straddles texel centres 16.5 and 17.5. Hardware interpolation
    // before exp is observably different from filtering the transmitted light.
    float axis=mode==4 ? uv.y : uv.x;
    return 256*saturate(axis*32-16.5);
}
RWStructuredBuffer<uint4> R:register(u0);
''',extracted, '[numthreads(1,1,1)]void main(){']
    cases=[]
    def add(x,y,s,m,w,expected=None,loss=None):
        row=len(cases)
        cases.append((w,expected,loss))
        code.append(f'{{mode={m};calls=0;float w={w:.12f};float v=CloudShaftColumnVisibility('
                    f'float3({x:.12f},{y:.12f},.5),{s:.12f},w);'
                    f'R[{row}]=uint4(asuint(v),asuint(w),calls,123);}}')
    for x in (.105,.143,.216,.375,.621,.758,.857,.895):
        for y in (.169,.332,.731,.846):
            add(x,y,1.1,0,.72,linear(x,y))       # A coarse cache preserves linear world fields
            add(x,y,.01,0,.72,bilinear(x,y),0) # below half a feature in both axes
            add(x,y,1.1,1,.72,.25,0)           # flat cache retains mixed confidence
            add(x,y,1.1,0,1,linear(x,y),0)    # no direct launch when all geometric tests pass
    # The x footprint is wide but y is well resolved. A step exclusively along y does not
    # lower confidence; a step across x does. At the centre the adjacent footprint contributes zero.
    for m in (2,3):
        add(5/32,17/32,.20,m,.72,loss=1 if m==2 else 0)
        add(4.5/32,17/32,.20,m,.72,loss=0)
    # A wide X footprint does not make a step solely along Y under-resolved (and
    # vice versa). Turning four taps into a 1D stencil by blending Y in hardware
    # would turn a 1% opaque contribution into exp(-2.56) instead of 99% light.
    for f in (0, .01, .05, .25, .5, .75, .95, .99, 1):
        u=(16.5+f)/32
        for coarse in (4./32, 4.5/32, 5./32, 5.25/32, 27.75/32):
            add(coarse,u,.20,4,.72,1-f,0)
            add(u,coarse,.20,5,.72,1-f,0)
    code.append('}')
    with tempfile.TemporaryDirectory() as tmp:
        s=Path(tmp)/'probe.hlsl';s.write_text('\n'.join(code))
        asm=Path(tmp)/'out.ll'
        subprocess.run([os.environ.get('DXC','dxc'),'-HV','2021','-T','cs_6_0','-E','main',
                        '-O3','-Ges','-WX','-Fc',asm,'-Fo',str(asm)+'.dxil',s],check=True)
        values=re.findall(r'bufferStore.i32\(i32 69, [^\n]*?, i32 (\d+), i32 0, i32 (\d+), i32 (\d+), i32 (\d+), i32 123',asm.read_text())
    assert list(range(len(cases)))==sorted(int(i) for i,*_ in values), 'probe did not resolve'
    def f(v):return struct.unpack('f',struct.pack('I',int(v)))[0]
    for i,v,w,n in values:
        src,expected,loss=cases[int(i)]
        assert int(n)==4, (i,n)
        if expected is not None:assert abs(f(v)-expected)<2e-5,(i,f(v),expected)
        assert 0<=f(w)<=src+1e-6,(i,f(w),src)
        if loss==0:assert abs(f(w)-src)<1e-6,(i,f(w),src)
        if loss==1:assert f(w)<src-.02,(i,f(w),src)
    print(f'PASS: {len(cases)} DXIL-folded world/grid interpolation and directional-confidence probes; four reads each')


if __name__=='__main__':
    test_columns()
