"""Check for phase-locked fog shafts as periodic cloud bands move across the camera.
Runs the real HeightFogCloudVisibility and shaft fallback on Vulkan with controlled
world-space cloud transmission. The oracle integrates a sinusoid times Beer attenuation.
Set DXC, VULKAN_INCLUDE, VK_DRIVER_FILES, LD_LIBRARY_PATH. Optional: --baseline-ref REV.
"""
from pathlib import Path
import argparse
import array
import cmath
import math
import os
import subprocess
import tempfile

from test_heightfog_cloud_measure import ROOT, DIR, SETUP, function

PHASES = 64
FREQUENCIES = 24
# Include pairs across common opacity transitions: abrupt changes would cause visible pops.
TAUS = (.01, .03, .1, .3, .9999, 1., 1.0001, 2., 3.9999, 4., 4.0001, 8., 16., 64.)
MODES = 4  # Direct / out-of-grid high / full grid / half grid.
COUNT = PHASES * len(TAUS) * FREQUENCIES * MODES


def command(argv, cwd):
    subprocess.run(argv, cwd=cwd, env={**os.environ, "XDG_CACHE_HOME": str(cwd / "cache")}, check=True)


def function_text(source, signature):
    start=source.index(signature); level=0
    for i in range(source.index('{',start),len(source)):
        if source[i]=='{': level+=1
        elif source[i]=='}':
            level-=1
            if not level: return source[start:i+1]
    raise ValueError(signature)


def build_shader(source, tmp):
    height = (DIR / 'HeightFog.hlsli').read_text(encoding='utf-8-sig')
    medium = (DIR / 'CloudMedium.hlsli').read_text(encoding='utf-8-sig')
    cloud = medium[medium.index('struct CloudShaftPath'):medium.index('#endif', medium.index('float CloudShaftTraceVisibility('))]
    funcs = source[source.index('// 雲の手前の霧'):source.index('// シーンの影を追わない')]
    # Use the edge fixture's endpoint setup. Replace the edge texture/column only.
    setup = SETUP.replace(function_text(SETUP, 'float Visibility('),
                          'static float phase, freq;\nfloat Visibility(float x) {'
                          ' return .5f + .5f * cos(6.28318530718f * (phase + freq*x/1000.0f)); }')
    setup = setup.replace(function_text(setup, 'float CloudMarchOpticalDepth('),
                          'float CloudMarchOpticalDepth(float3 p,float3 sun,float extent,float radius)'
                          '{ ++directCalls; return -log(max(Visibility(p.x),1.e-34f)); }')
    # The reused fixture has compact one-line definitions; do not depend on their layout.
    if 'float3 CloudSunGridCoord(' not in setup:
        raise ValueError('Unexpected cloud fixture functions; refusing to test a different kernel')
    shader = setup + function(height, 'float HeightFogOpticalDepth(') + '\n#include "HeightFogShadowSampling.hlsli"\n' + cloud + '\n' + funcs
    shader += '\nstatic const float taus[] = {' + ','.join(f'{t:.9f}f' for t in TAUS) + '};\n'
    shader += f'''
RWStructuredBuffer<float4> outputData:register(u0);
[numthreads(64,1,1)] void main(uint3 id:SV_DispatchThreadID) {{
    uint i=id.x;
    float tau=taus[(i/64) % {len(TAUS)}];
    phase=(i%64)/64.0f;
    freq=((i/{len(TAUS)*64}) % {FREQUENCIES})+1;
    mode=i/{len(TAUS)*64*FREQUENCIES}; topY=100000; xExtent=1000;
    CloudSunGrid=float4(0,0,-20,topY); CloudSunSampling=float4(128,24,40,0);
    HeightFogParams0=float4(1,tau/1000.0f,0,80); directCalls=0; gridCalls=0;
    float v=HeightFogCloudVisibility(float3(0,0,0),float3(1,0,0),1000,float3(0,1,0),exp(-tau));
    outputData[i]=float4(v,directCalls,gridCalls,0);
}}
'''
    (tmp / 'bands.hlsl').write_text(shader, encoding='utf-8')
    command([os.environ.get('DXC','dxc'),'-E','main','-T','cs_6_0','-HV','2021','-WX','-O3','-spirv',
             '-fspv-target-env=vulkan1.2','-fvk-bind-register','u0','0','4','0','-I',str(DIR),
             '-Fo','bands.spv','bands.hlsl'],tmp)


def prep_runner(tmp):
    template = (ROOT / 'tools/test_unified_field_software_vulkan.cpp').read_text(encoding='utf-8-sig')
    (tmp / 'harness.inc').write_text(template.split('int main() {')[0])
    (tmp / 'run.cpp').write_text('''#include "harness.inc"
int main() {
    Harness h; h.Init(); Buffer b; constexpr unsigned count=COUNT;
    h.Alloc(b,count*16); h.Bind(4,b); auto s=h.Compile("bands.spv","main");
    h.Dispatch({{s,count/64}}); std::ofstream f("out.bin",std::ios::binary);
    f.write(reinterpret_cast<const char*>(b.data),count*16); Require(f.good(),"write bands");
}
'''.replace('count=COUNT',f'count={COUNT}'))
    command([os.environ.get('CXX','c++'),'-std=c++20','-O2','-I'+os.environ.get('VULKAN_INCLUDE','/usr/include'),
             '-I'+str(ROOT/'source'),'run.cpp','-l:libvulkan.so.1','-o','run'],tmp)


def evaluate(source, tmp):
    build_shader(source,tmp)
    command([str(tmp / 'run')],tmp)
    buf=array.array('f')
    with (tmp/'out.bin').open('rb') as f: buf.fromfile(f,4*COUNT)
    result={}
    for mode in range(MODES):
        for k in range(1,FREQUENCIES+1):
            for it,tau in enumerate(TAUS):
                # exp(i*2*pi*k)==1 for integer k and the visibility mass is normalized;
                # integral exp(-tau*s+i*2*pi*k*s)*tau/(1-exp(-tau)) ds = tau/(tau-i*2*pi*k).
                harmonic=tau/(tau-2j*math.pi*k)
                base=((mode*FREQUENCIES+k-1)*len(TAUS)+it)*PHASES
                group=buf[4*base:4*(base+PHASES):4]
                counts=buf[4*base+1:4*(base+PHASES):4]
                grids=buf[4*base+2:4*(base+PHASES):4]
                assert min(group)>=0 and max(group)<=1.00001 and all(map(math.isfinite,group))
                assert min(counts)>=0 and max(counts)<=8 and min(grids)>=0 and max(grids)<=10
                diffs=[v-(.5+.5*(harmonic*cmath.exp(2j*math.pi*j/PHASES)).real)
                       for j,v in enumerate(group)]
                result[mode,k,tau] = math.sqrt(sum(e*e for e in diffs)/len(diffs))
    return result,buf[0::4]


def main():
    parser=argparse.ArgumentParser(); parser.add_argument('--baseline-ref'); args=parser.parse_args()
    basefile='shader/hlsl/HeightFogSky.hlsli'
    candidate=(ROOT/basefile).read_text(encoding='utf-8-sig')
    with tempfile.TemporaryDirectory(prefix='heightfog-bands-') as tmp:
        tmp=Path(tmp); prep_runner(tmp)
        curr,image=evaluate(candidate,tmp)
        if args.baseline_ref:
            prev,_=evaluate(subprocess.check_output(['git','show',args.baseline_ref+':'+basefile],
                                      cwd=ROOT).decode('utf-8-sig'),tmp)
            for lo,hi in [(.01,.3),(1,4),(16,64)]:
                keys=[key for key in curr if lo<=key[2]<=hi]
                rms=lambda x: math.sqrt(sum(x[key]**2 for key in keys)/len(keys))
                print(f'  tau {lo:g}–{hi:g}: old/new combined visibility RMS {rms(prev):.6f} / {rms(curr):.6f}')
            print('  direct 8 bands, tau .3: old/new visibility phase RMS',
                  f'{prev[0,8,.3]:.6f} / {curr[0,8,.3]:.6f}')
    thick = [v for (mode,k,tau),v in curr.items() if tau>=16]
    thick_rms = math.sqrt(sum(e*e for e in thick)/len(thick))
    assert thick_rms <= .05, ('dense moving-band RMS',thick_rms)
    # Low-opacity near-horizon: quantiles are close to equidistant. If all 8 taps
    # lock to the 8 repeating cloud bands this error is ~.30 instead of ~.017.
    assert curr[0,8,.3] <= .023 and curr[0,8,.03] <= .006, (curr[0,8,.3],curr[0,8,.03])
    jump=0.
    for it0,it1 in [(4,6),(8,10)]:
        for mode in range(MODES):
            for k in range(FREQUENCIES):
                base=(mode*FREQUENCIES+k)*len(TAUS)*PHASES
                for phase in range(PHASES):
                    jump=max(jump,abs(image[base+it0*PHASES+phase]-image[base+it1*PHASES+phase]))
    assert jump <= .005, ('discontinuous transition across near-identical optical depths',jump)
    print(f'PASS: {COUNT:,} HLSL samples ({FREQUENCIES} spatial frequencies × {PHASES} motion phases), max threshold change {jump:.6g}')


if __name__=='__main__': main()
