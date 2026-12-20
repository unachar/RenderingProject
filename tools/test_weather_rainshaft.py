"""Dispatch production distant-rain code using DXC + CPU Vulkan; numpy double-precision
point sampling is an independent 4096-step world-space optical-depth oracle.
This does not measure GPU time or substitute for a native engine screenshot.
"""
import math
import os
from pathlib import Path
import random
import struct
import subprocess
import tempfile

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / 'shader/hlsl'
BG = np.array((.9, .8, 1.8))
LIGHT = np.array((.11, .17, .35))
MID = (np.arange(4096, dtype=np.float64)+.5) / 4096

def ref(c):
    a,b,identity,ro,rd,layer=c
    cx,cz,iw,supply=a
    dy=rd[1]; t0,t1=64., min(8000.,ro[3])
    if supply<=0 or layer[1]<=layer[0]: return 0.
    if dy==0:
        if not layer[0]<=ro[1]<layer[1]: return 0.
    else:
        low,high=sorted((np.array(layer[:2])-ro[1])/dy)
        t0=max(t0,low);t1=min(t1,high)
    if t0>=t1:return 0.
    t=t0+(t1-t0)*MID
    h=np.clip((ro[1]+dy*t-layer[0])/(layer[1]-layer[0]),0,1)
    x,z=ro[0]+t*rd[0],ro[2]+t*rd[2]
    side=(-x*cz+z*cx)*iw
    phase=b[0]+(x*cx+z*cz+rd[3]*h)*iw/3+0.13*np.sin(side*math.tau/4+b[1])+0.045*np.sin(side*math.tau/1.7+b[2])
    near=np.floor(phase+.5)
    # Match uint32 modular PCG, but calculate the point density without the shader's filtering.
    i=(near.astype(np.int64)+identity[1]).astype(np.uint32)
    state=(identity[0]+i*747796405)*2891336453+277803737
    word=((state>>((state>>28)+4))^state)*747796405
    bits=word^(word>>22)
    w=.21+.10*(bits>>16)/65535; center=.14*((bits&65535)/65535-.5)
    def sm(v):
        v=np.clip(v,0,1)
        return v*v*(3-2*v)
    rain=sm((w-np.abs(phase-near-center))/(w*.70))
    window=sm((t-64)/160)*(1-sm((t-4800)/3200))*(1-sm((h-.8)/.2))
    return .00048*supply*(t1-t0)*np.mean(window*rain)

def main():
    r=random.Random(92374); cases=[]
    for i in range(1792):
        theta=r.uniform(-math.pi,math.pi); yaw=r.uniform(-math.pi,math.pi); pitch=r.uniform(-.65,.65)
        w=[25,50,100,250,600,1800,5000,1000000][i%8]
        a=(math.cos(theta),math.sin(theta),1/w,r.uniform(.4,1))
        b=(r.random()-.5,r.random()*math.tau,r.random()*math.tau,0)
        identity=(r.getrandbits(32),r.getrandbits(32),0,0)
        ro=(r.uniform(-150,150),r.uniform(-3,3),r.uniform(-150,150),r.choice([80,250,1000,4000,12000,1.e7]))
        rd=(math.cos(yaw)*math.cos(pitch),math.sin(pitch),math.sin(yaw)*math.cos(pitch),r.choice([0,45,108,216]))
        # Ground, inside, below and above the precipitation slab.
        lo=r.choice([-5900,-1700,-600,-2,180]); layer=(lo,lo+r.choice([500,900,1600]),0,0)
        cases.append((a,b,identity,ro,rd,layer))
    # Physically different cases at a dry observer with a remote wet cell. Test distant rain
    # visibility, blocker depth, dry/snow suppression, parallel slab exclusion, and monotonicity.
    for i in range(64):
        a=(1,0,1/1200,1); b=(.49,0,0,0); ident=(1337,0,0,0)
        ro=(0,0,0,[50,160,560,1800,5000,18000][i%6]); rd=(1,0,0,0)
        layer=(-80,1200,0,0)
        if i==6:a=(1,0,1/1200,0);ro=(0,0,0,18000)
        if i==7:layer=(500,1200,0,0);ro=(0,0,0,18000)
        if i==8:ro=(0,3000,0,18000)
        if i==9:layer=(0,0,0,0)
        if i==10:ro=(0,0,0,18000);rd=(0,-1,0,0)
        cases.append((a,b,ident,ro,rd,layer))
    # Rebase the local observer chart across positive, negative and wrapped cells without
    # moving the physical ray. This mimics editor camera/orthographic origin changes.
    start_rebase=len(cases)
    for i in range(64):
        c=cases[4*i+1]; a,b,ident,ro,rd,layer=c
        dx=r.uniform(-9000,9000);dz=r.uniform(-9000,9000)
        q=b[0]+(dx*a[0]+dz*a[1])*a[2]/3; k=math.floor(q+.5)
        z=(-dx*a[1]+dz*a[0])*a[2]
        converted=(q-k,math.remainder(b[1]+z*math.tau/4,math.tau),
                   math.remainder(b[2]+z*math.tau/1.7,math.tau),b[3])
        cases.append((a,converted,(ident[0],(ident[1]+k)&0xffffffff,0,0),
                      (ro[0]-dx,ro[1],ro[2]-dz,ro[3]),rd,layer))
    start_motion=len(cases)
    for g in range(12):
        angle=g*math.tau/12
        w=(25,80,250,600,1800,5000)[g%6]
        for t in range(64):
            a=(1,0,1/w,.85)
            b=(.19,2.1,-.75,0); ident=(1337,0xfffffffE,0,0)
            ro=(.4*t,0.,.23*t,3600); rd=(math.cos(angle),0.,math.sin(angle),150)
            cases.append((a,b,ident,ro,rd,(-40,1200,0,0)))
    start_depth=len(cases)
    for g in range(12):
        angle=g*math.tau/12
        w=(25,80,250,600,1800,5000)[g%6]
        for t in range(64):
            a=(1,0,1/w,1.)
            b=(.25,1.8,-1,0); ident=(12009,0,0,0)
            ro=(0,0,0,64+t*126.)
            rd=(math.cos(angle),0.,math.sin(angle),210)
            cases.append((a,b,ident,ro,rd,(-30,950,0,0)))
    n=len(cases)
    with tempfile.TemporaryDirectory(prefix='rainshafts-') as tmp:
        wd=Path(tmp)
        def run(*cmd):
            subprocess.run(list(map(str,cmd)),cwd=wd,check=True)
        dxc=os.environ.get('DXC','dxc')
        fixture=ROOT/'tools/weather_rainshaft_fixture.hlsl'
        args=['-T','cs_6_0','-E','Check','-O3','-WX','-Ges','-I',SH,fixture]
        run(dxc,*args,'-Fo','fx.dxil')
        run(dxc,*args,'-spirv','-fspv-target-env=vulkan1.2','-fvk-bind-register','t0','0','1','0',
            '-fvk-bind-register','u1','0','4','0','-Fo','fx.spv')
        def pack(c):
            a,b,ident,ro,rd,layer=c
            return struct.pack('<8f4I12f',*a,*b,*ident,*ro,*rd,*layer)
        (wd/'cases.bin').write_bytes(b''.join(map(pack,cases)))
        harness=(ROOT/'tools/test_unified_field_software_vulkan.cpp').read_text().split('using V3 =')[0]
        (wd/'check.cpp').write_text(harness+'''
int main(){
    Harness h; h.Init(); Buffer input, out; h.Alloc(input,N*96); h.Alloc(out,N*16);
    std::ifstream f("cases.bin",std::ios::binary);
    Require(bool(f.read(static_cast<char*>(input.data),N*96)), "inputs");
    h.Bind(1,input);h.Bind(4,out); auto p=h.Compile("fx.spv","Check"); h.Dispatch({{p,N/64}});
    std::ofstream o("out.bin",std::ios::binary);
    Require(bool(o.write(static_cast<char*>(out.data),N*16)), "output");
}
'''.replace('N*',str(n)+'*').replace('N/64',str(n//64)))
        run(os.environ.get('CXX','c++'),'-std=c++17','-O2','-Wall','-Wextra','-Werror','-pedantic',
            '-I'+os.getenv('VULKAN_INCLUDE','/usr/include'),'-I'+str(ROOT/'source'),'check.cpp','-l:libvulkan.so.1','-o','check')
        run(wd/'check')
        actual=np.fromfile(wd/'out.bin',np.float32).reshape(-1,4)
    expected=np.array([ref(c) for c in cases]); tau=actual[:,3]
    assert np.isfinite(actual).all() and tau.min()>=0
    assert np.max(np.abs(actual[:,:3]-(LIGHT+(BG-LIGHT)*np.exp(-tau[:,None]))))<2e-5
    leaks=np.where((expected[:1792]==0)&(tau[:1792]>3e-6))[0]
    if len(leaks):
        print('reject finite segment leak:',[(int(i),float(tau[i]),cases[i]) for i in leaks[:2]],flush=True)
    assert np.max(np.abs(actual[:1792][expected[:1792]==0,:3]-BG))<1.0e-5, 'leaked through dry cell or blocker'
    for i in [0,1,2,6,7,8,9,10]: assert tau[1792+i]==0, i
    assert np.all(np.diff(tau[1792:1798])>=0) and tau[1796]>.2, tau[1792:1798]
    rebaseDiff=np.abs(np.expm1(-tau[start_rebase:start_motion])-np.expm1(-tau[1:257:4]))
    print('64 chart rebases max opacity difference:',rebaseDiff.max())
    assert rebaseDiff.max()<6e-5
    move=np.diff(np.expm1(-tau[start_motion:start_depth]).reshape(-1,64),axis=1)
    refMove=np.diff(np.expm1(-expected[start_motion:start_depth]).reshape(-1,64),axis=1)
    print('moving ray max step and max step error',np.max(np.abs(move)),np.max(np.abs(move-refMove)))
    assert np.max(np.abs(move-refMove))<.04
    depthStep=np.diff(-np.expm1(-tau[start_depth:]).reshape(-1,64),axis=1)
    print('depth sweeps: largest decrease in opacity:',depthStep.min())
    assert depthStep.min()>=-1e-5, "increasing visible path cannot reduce precipitation"
    diff=np.abs(np.expm1(-tau)-np.expm1(-expected))
    for i,w in enumerate([25,50,100,250,600,1800,5000,1000000]):
        err=diff[i:1792:8]
        print(f'width {w:7}m   opacity RMS {np.sqrt(np.mean(err**2)):.6f}  max {err.max():.6f}')
    print('all rays',n,'opaque/cutoff/dry',int(np.sum(tau==0)), 'wet',int(np.sum(tau>0)),flush=True)
    assert np.sqrt(np.mean(diff*diff))<.016 and np.quantile(diff,.99)<.06
    thick=diff[np.array([c[0][2]<=1/600 for c in cases])]
    print(f"broad fronts, worst opacity error: {thick.max():.6f}")
    assert thick.max()<.035

if __name__=='__main__': main()
