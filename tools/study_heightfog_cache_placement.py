"""Screen two fixed-budget column placements against the current production shader.

DXC=... VULKAN_INCLUDE=... python3 tools/study_heightfog_cache_placement.py --resolution 128
Repeat with 64 (includes strong/weak/empty/90° controls) and 256. --strict returns failure
on any rejected candidate; report-only is the default. No Git history needed.

Only the sampled lattice is changed: the double-precision texture producer uses its own
inverse map, and the actual shader uses the matching forward map. Confidence geometry,
physical oracle and number of direct/texture calls must remain identical. Half-power has
a C1 outer tail but loses coverage near the texture border; fixed-band preserves both
the resolved centre and the outer four texels, with local density ranging 0.5–1.5x.
At introduction on llvmpipe, original/half-power/fixed-band primary peaks were
.228766/.275041/.319085; both alternatives failed 9 of 12 orientation/resolution groups.
These are rejected experiments, not selectable render modes, frame times, or RTX results.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

from test_heightfog_multilayer_holdout import ROOT, ANGLES, build_shader, once, rows, metrics

# Domain variable d=1-2*abs(uv-.5). Transforms return the same uv at unmodified
# coordinates, to avoid changing rounding in the fully resolved centre.
HALF = """
static const float Join=.375;
float2 studyUV(float2 uv,float resolution,float spacing) {
    float2 v=uv-.5,d=1-2*abs(v),r=d/(Join+d);
    return select(d<Join,.5+.5*sign(v)*(1-4*Join*r*r),uv);
}
float2 studyX(float2 u,float2 d,float resolution,float spacing,out bool2 changed) {
    changed=d<Join;
    return select(changed,sign(u-.5)*(.5/Join)*(1-Join+2*(sqrt(Join/d)-1)),(u-.5)/d);
}
"""
BAND = """
float2 studyUV(float2 uv,float resolution,float spacing) {
    float e=8/resolution,a=sqrt(1.6*spacing);
    float2 v=uv-.5,d=1-2*abs(v),t=saturate((d-e)/(a-e)),m=t-.5;
    float2 bump=select(abs(m)<.25,.25-2*m*m,2*min(t,1-t)*min(t,1-t));
    return select((d>e)&(d<a),.5+.5*sign(v)*(1-(d-.5*bump*(a-e))),uv);
}
float2 studyX(float2 u,float2 d,float resolution,float spacing,out bool2 changed) {
    float e=8/resolution,a=sqrt(1.6*spacing);
    float2 v=saturate((d-e)/(a-e)),m=v-.375;
    float2 t=select(v<.1875,2*v/(1+sqrt(saturate(1-4*v))),
             select(v>.6875,1-2*(1-v)/(1+sqrt(1+4*(1-v))),.5+2*m/(1+sqrt(max(0,1+4*m)))));
    float2 physical=e+(a-e)*t;
    changed=(d>e)&(d<a);
    return select(changed,sign(u-.5)*.5*(1-physical)/physical,(u-.5)/d);
}
"""

def transform(s, layout):
    f = 'f = lerp(f, physical, smoothstep(0.5, 1.0, footprint));'
    # Replace only the sampled horizontal coordinates and the corresponding world-space
    # interpolation fraction. Actual filtering, opacity conversion, tap scheduling, and
    # original physical confidence remain the production code.
    s=once(s,'float2 pixel = clamp(coord.xy * resolution - 0.5, 0, resolution - 1);',
             'float2 pixel = clamp(studyUV(coord.xy,resolution,relativeSpacing)*resolution - 0.5,0,resolution-1);')
    s=once(s,f,'''bool2 ml,mr;
        float2 xl=studyX(a/resolution,dLeft,resolution,relativeSpacing,ml);
        float2 xr=studyX(b/resolution,dRight,resolution,relativeSpacing,mr);
        float2 actual=saturate(((coord.xy-.5)/denom-xl)/max(xr-xl,1e-6));
        physical=select(ml|mr,actual,physical);
        '''+f)
    return (HALF if layout=='half-power' else BAND)+s

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--resolution', choices=(64,128,256),type=int,default=64)
    p.add_argument('--strict', action='store_true')
    a=p.parse_args()
    rejected=set()
    with tempfile.TemporaryDirectory(prefix='shaft-placement-') as tmp:
        path=Path(tmp)
        subprocess.run([os.getenv('CXX','c++'),'-std=c++20','-O2','-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),
                        '-I'+str(ROOT/'source'),str(ROOT/'tools/heightfog_multilayer_edge_fixture.cpp'),
                        '-l:libvulkan.so.1','-o',str(path/'run')],check=True)
        for holdout in ((False,True) if a.resolution==64 else (True,)):
            scene=f'holdout{a.resolution}' if holdout else 'primary'
            for layout in ('original','half-power','fixed-band'):
                alt=layout!='original'
                build_shader(None,a.resolution,path,holdout=holdout,transform=(lambda s:transform(s,layout)) if alt else None)
                # Alternate layouts are diagnostic. The original primary gate runs unchanged.
                subprocess.run([str(path/'run'),'probe.spv',layout if alt else 'current',
                                'report' if alt or holdout else 'strict','records',scene]+([layout] if alt else []),
                               cwd=path,check=True,stdout=subprocess.DEVNULL)
                result=rows(path/'records')
                if not alt: reference=result
                for i,name in enumerate(ANGLES if holdout else ('strong','weak','empty','rotated')):
                    old,data=reference[i],result[i]
                    if any(old[j::5]!=data[j::5] for j in (1,2,3,4)):
                        raise ValueError(f'{layout}: physical reference, per-ray work, or confidence classification changed')
                    m,b=metrics(data),metrics(old)
                    passed=all(x<=y+.0005 for x,y in zip(m[:4],b[:4]))
                    if not holdout and i==0: passed &= m[1]<.25
                    if not holdout:
                        # Same guard as the primary quality test: pure off-grid or fully
                        # resolved cells should not change. Do not excuse changes there.
                        passed &= all(old[k]==data[k] for k in range(0,len(old),5)
                                      if (old[k+2]==0 or old[k+3]==0) and old[k+4]==0)
                        if i==2: passed &= old[::5]==data[::5]
                    if not passed: rejected.add(layout)
                    print(f'{scene} {name} {layout}: RMS {m[0]:.6f}, peak {m[1]:.6f}, motion {m[2]:.6f}, '
                          f'cut {m[3]:.6f}; direct/grid {m[4]}/{m[5]}: {"PASS" if passed else "REJECT"}',flush=True)
    if rejected and a.strict: raise SystemExit('rejected placements: '+', '.join(sorted(rejected)))

if __name__=='__main__':
    main()
