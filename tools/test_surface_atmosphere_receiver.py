"""Receiver-atmosphere transport reuse: float-exact HDR and volume results across both projections.
Set SURFACE_ATMOSPHERE_BENCH=1 for optional paired software timings; not an engine frame benchmark.
"""
from pathlib import Path
import os
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'
TOOLS = ROOT / 'tools'

def function(s, name):
    begin = s.index(name)
    return s[begin:s.index('\n}',begin) + 2]

prefix='''
cbuffer Test : register(b0){
 float4 AtmosphereParams0,AtmosphereParams1,AtmosphereColor0,AtmosphereColor1,AtmosphereCamera;
 float4x4 PPInvViewProjection,View,Projection;uint4 Mode;
}
#include "CameraProjection.hlsli"
RWStructuredBuffer<uint4> Out:register(u0);
static uint evals;
'''
entry='''
[numthreads(64,1,1)]void main(uint i:SV_DispatchThreadID){
  float3 pos=(float3(int(i%37)-18,int((i/17u)%13)-6,int((i/3u)%31)-12)*float3(17.3,.096,9.1));
  if((i&31u)==1)pos=AtmosphereCamera.xyz;
  if((i&31u)==2)pos=AtmosphereCamera.xyz + float3(.0004,.0002,0);
  if((i&31u)==3)pos=AtmosphereCamera.xyz + float3(.001,.00002,0);
  if((i&31u)==4)pos.y=129000;
  float3 total=0;float accum=0;evals=0;
  @INIT@
  [loop]for(uint j=0;j<Mode.x;++j){
    bool reject=Mode.y==1u || (Mode.y==2u && (i+j)%3u==0u) || (Mode.y==3u && (i+j)%11u!=0u);
    if(reject)continue;
    float3 d=normalize(float3(int(j%11u)-4,float(int(j%13u)-5)+.015*i,int(j%3u)-1)+float3(.3,1,.2));
    if((j+i)%23u==3u)d=0; if((j+i)%31u==11u)d*=.001f;
    float3 rgb=float3(1.3f,2.1f,.5f)*(.01f*(i%15)+j+ .75f);
    if(i%37u==3u)rgb*=6013.75;
    float3 shadow=float3(float((i+3*j)%11u)/10.f,(i+j)%4u?(j%5u)*.22f:0,1.);
    float volume=float((i+j)%7u)*.3f;
    float3 col=rgb*shadow;
    @PREP@
    if(Mode.w!=1u){
      col=@CALL@(pos,d,col,volume);
      total+=col;accum+=volume;
    }
    if(Mode.w!=0u){
      float tmp=0;float3 toon=@CALL@(pos,d,rgb,tmp);
      total+=toon*float3(.541f,.236f,.82f);accum+=tmp*.43f;
    }
  }
  Out[2*i]=asuint(float4(total,accum));Out[2*i+1]=evals.xxxx;
}'''

def test_surface_atmosphere_receiver():
    current = (SH/'common.hlsl').read_text()
    surface = (SH/'SurfaceLighting.hlsli').read_text()
    deferred = (SH/'DeferredLightingPS.hlsl').read_text()
    assert surface.count('acc.Atmosphere = PrepareSurfaceAtmosphereReceiver(worldPos);') == 1
    assert surface.count('ApplySurfaceAtmosphereReceiver(acc.Atmosphere,') == 3
    assert deferred.count('acc.Atmosphere = PrepareSurfaceAtmosphereReceiver(position);') == 1
    # Only the bounded per-surface light loops share this data; the generic entry remains callable.
    frozen = (TOOLS/'surface_atmosphere_receiver_reference.hlsli').read_text()
    standalone = function(current, 'float3 ApplyAtmosphereToLightCommon(')
    production = current[current.index('struct SurfaceAtmosphereReceiver'):current.index('float3 AtmosphereAmbientCommon(')]
    assert standalone in production and 'PrepareSurfaceAtmosphereReceiver(worldPos)' in standalone
    normalize = function(current,'float3 SafeNormalizeCommon(')
    assert 'lenSq > 0.000001f' in normalize and 'lengthSquared > 0.000001f' in production
    shared = (normalize + function(current,'float3 SurfaceViewDirectionCommon(') +
              function(current,'float3 SurfaceCameraOriginCommon(') +
              function(current,'float3 ReconstructPostProcessCameraOriginCommon(float3 worldPosition, float3 cameraPosition)\n{'))
    shared += current[current.index('float RayleighPhaseCommon('):current.index('// Receiver-only transport.')]
    with tempfile.TemporaryDirectory(prefix='surface-atmosphere-receiver-') as scratch:
        wd = Path(scratch)
        def run(*args):
            subprocess.run(list(map(str,args)), cwd=wd, check=True)
        dxc = os.environ.get('DXC','dxc')
        for variant in ('old','eager','standalone'):
            for post in (False, True):
                for counted in (False, True):
                    body = frozen if variant=='old' else production
                    start = ('SurfaceAtmosphereReceiver receiver=PrepareSurfaceAtmosphereReceiver(pos);'
                             if variant=='eager' else '')
                    call = ('ApplySurfaceAtmosphereReceiver(receiver,' if variant == 'eager'
                            else 'ApplyAtmosphereToLightCommon(pos,')
                    main = entry.replace('@INIT@',start).replace('@PREP@','').replace('@CALL@(pos,',call)
                    if counted:
                        needle = '    float3 toCamera = origin - worldPos;'
                        assert body.count(needle)==1
                        body = body.replace(needle,'    ++evals;\n'+needle)
                    (wd/'probe.hlsl').write_text(prefix+shared+body+main)
                    run(dxc,'-I',SH,'-O3','-WX','-Ges','-HV','2018','-T','cs_6_0','-E','main',
                        *(['-DSHADER_POSTPROCESS=1'] if post else []),
                        '-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                        '-fvk-bind-register','b0','0','0','0','-fvk-bind-register','u0','0','1','0',
                        'probe.hlsl','-Fo',f'{variant}{int(post)}{int(counted)}.spv')
        harness=(TOOLS/'test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'harness.inc').write_text(harness.replace('class Harness {','struct Harness {'))
        run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'-I'+str(wd),
            TOOLS/'surface_atmosphere_receiver_vulkan.cpp','-l:libvulkan.so.1','-o','test')
        run(wd/'test')
if __name__=='__main__':
    test_surface_atmosphere_receiver()
