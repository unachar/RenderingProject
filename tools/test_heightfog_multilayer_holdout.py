"""Additional angular holdouts for height-fog shafts; no changes to the primary acceptance test.

DXC=/path/to/dxc VULKAN_INCLUDE=/path/to/include python3 tools/test_heightfog_multilayer_holdout.py \
    --baseline-ref 89a4f51 --resolution 64 --strict-paired

Resolutions: 64 deliberately stresses an unresolved cache; 128 is the production minimum,
256 the default. The analytic fields, fully initialized static volume, path, and displaced cache
centres are synthetic: results do not measure engine FPS or actual screen errors. Absolute
peaks are diagnostic, not a claim that a previous round met .25 at each new orientation.
Reference 89a4f51 / llvmpipe: N64 peaks .300106/.356785/.424892/.503871 in angle order;
N128 .308895/.334285/.336016/.490688; N256 .343673/.418847/.461748/.348653.
Each resolution measures 36,864 different rays; 3 resolutions make 110,592 cases.
"""
import argparse
from array import array
from math import cos, radians, sin, sqrt
import os
from pathlib import Path
import subprocess
import tempfile

from test_heightfog_multilayer_edge import ROOT, INC, source

ANGLES = (-35, 37, 115, 163)
CASES = 4 * 3 * 12 * 64  # centre, profile, lane, camera frame

def once(string, old, new):
    if string.count(old) != 1:
        raise ValueError(f'primary probe contract changed: {old}')
    return string.replace(old, new)

def build_shader(rev, res, path, *, holdout=True, transform=None):
    def shader(name):
        return (subprocess.check_output(['git', 'show', f'{rev}:shader/hlsl/{name}'], cwd=ROOT).decode('utf-8-sig')
                if rev else (INC/name).read_text(encoding='utf-8-sig'))
    s = source(shader('HeightFogSky.hlsli'), shader('CloudMedium.hlsli'), shader('HeightFog.hlsli'))
    if holdout:
        cs, ss = (','.join(f'{fn(radians(a)):.12f}' for a in ANGLES) for fn in (cos, sin))
        s = once(s, 'if(frameSize.z==3)foot=float2(foot.y-14,29-foot.x);',
                 f'const float4 c=float4({cs}),s=float4({ss}); uint j=frameSize.z; '
                 'foot=float2(c[j]*foot.x+s[j]*foot.y-14,c[j]*foot.y-s[j]*foot.x+29);')
        s = once(s, 'frameSize.z==1 ? (1.0/64.0) : frameSize.z==2 ? 0.0 : 1.0', '1.0')
        s = once(s, 'CloudSunSampling=float4(64,24,40,0)', f'CloudSunSampling=float4({res},24,40,0)')
    elif res!=64:
        raise ValueError('the primary fixture uses a 64-column grid')
    if transform:
        s=transform(s)
    (path/'HeightFogShadowSampling.hlsli').write_text(shader('HeightFogShadowSampling.hlsli'))
    (path/'probe.hlsl').write_text(s)
    subprocess.run([os.getenv('DXC','dxc'),'-spirv','-fspv-target-env=vulkan1.2','-fvk-use-dx-layout',
                    '-fvk-t-shift','1','0','-fvk-s-shift','2','0','-fvk-u-shift','4','0','-T','cs_6_0',
                    '-E','main','-HV','2021','-O3','-WX','-Ges','-I',str(INC),'probe.hlsl','-Fo','probe.spv'],
                   cwd=path,check=True)

def rows(path):
    data = array('d')
    data.frombytes(path.read_bytes())
    if len(data) != 4*CASES*5:
        raise ValueError('incomplete readback')
    return [data[i*CASES*5:(i+1)*CASES*5] for i in range(4)]

def metrics(data):
    errors = [v-r for v,r in zip(data[::5], data[1::5])]
    motion = cut = 0.
    for i in range(len(errors)):
        f, lane = i%64, (i//64)%12
        if f:
            delta = abs(errors[i]-errors[i-1])
            if f==32 and lane>=6:
                cut=max(cut,delta)
            else:
                motion=max(motion,delta)
    return (sqrt(sum(e*e for e in errors)/len(errors)), max(map(abs,errors)), motion, cut,
            int(sum(data[2::5])),int(sum(data[3::5])))

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--baseline-ref')
    p.add_argument('--strict-paired', action='store_true', help='reject paired RMS/peak/motion/cut growth > .0005 or lookup growth')
    p.add_argument('--resolution', type=int, choices=(64,128,256), default=64)
    args=p.parse_args()
    if args.strict_paired and not args.baseline_ref:
        p.error('--strict-paired requires --baseline-ref')
    with tempfile.TemporaryDirectory(prefix='holdout-shafts-') as tmp:
        path=Path(tmp)
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        '-I'+str(ROOT/'source'),str(ROOT/'tools/heightfog_multilayer_edge_fixture.cpp'),
                        '-l:libvulkan.so.1','-o',str(path/'run')], check=True)
        base=None
        failures=[]
        for rev in ([args.baseline_ref] if args.baseline_ref else [])+[None]:
            build_shader(rev,args.resolution,path)
            subprocess.run([str(path/'run'),'probe.spv',rev or 'current','report','results.bin',f'holdout{args.resolution}'],cwd=path,check=True,stdout=subprocess.DEVNULL,
                           env={**os.environ,'XDG_CACHE_HOME':str(path/'cache')})
            results=rows(path/'results.bin')
            for i, data in enumerate(results):
                m=metrics(data)
                print(f'{rev or "current"} N{args.resolution} {ANGLES[i]:+}deg, {CASES} rays: '
                      f'RMS {m[0]:.6f}, peak {m[1]:.6f}, motion {m[2]:.6f}, cut {m[3]:.6f}, direct/grid {m[4]}/{m[5]}')
                if base is not None:
                    old=base[i]
                    if old[1::5]!=data[1::5]:
                        raise ValueError('mismatched physical reference')
                    baseline_metrics=metrics(old)
                    same_cost=all(a<=b for a,b in zip(m[4:],baseline_metrics[4:]))
                    quality=all(a<=b+.0005 for a,b in zip(m[:4],baseline_metrics[:4]))
                    if not (same_cost and quality):
                        failures.append(ANGLES[i])
            if rev:
                base=results
        if failures and args.strict_paired:
            raise SystemExit(f'paired holdout regression at {failures} degrees')

if __name__=='__main__':
    main()
