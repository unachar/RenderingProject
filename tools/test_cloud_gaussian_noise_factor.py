"""Compile-fold production Gaussian erosion: same world signal for every ray."""
import os
from pathlib import Path
import re
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
shader = r'''
#include "CloudGaussianNoise.hlsli"
RWStructuredBuffer<uint4> Results : register(u0);
[numthreads(1,1,1)] void main() {
    CloudGaussianLobe l;
    l.center=float3(15,30,-20);
    l.sigma=float3(78,3.7,75);
    l.peak=.8;
'''
points = [(x,y,z) for x in (-139,-28,17,140) for y in (25,30,35) for z in (-162,17,130)]
for i,(x,y,z) in enumerate(points):
    shader += f'''
    const float3 p{i}=float3({x},{y},{z});
    const float4 settings{i}=float4(0.006,0.04,1,0.12);
    const float4 field{i}=float4(1,0,1600,1337);
    const float a{i}=CloudGaussianNoiseFactor(l,p{i},settings{i},field{i});
    const float b{i}=CloudGaussianNoiseFactor(l,p{i},float4(.006,.04,0,.12),field{i});
    const float c{i}=CloudGaussianNoiseFactor(l,p{i},settings{i},float4(1,128,1600,1337));
    const float d{i}=CloudGaussianNoiseFactor(l,p{i},float4(.006,.04,.18,.12),field{i});
    Results[{2*i}]=asuint(float4(a{i},b{i},c{i},d{i}));
    Results[{2*i+1}]=asuint(float4(
        CloudGaussianNoiseFactor(l,p{i},settings{i},float4(1,18,1600,1337)),
        CloudGaussianNoiseFactor(l,p{i},settings{i},float4(1,0,1600,1600)),
        CloudGaussianNoiseFactor(l,p{i},float4(.001,.008,1,.12),field{i}),
        CloudGaussianNoiseFactor(l,p{i},settings{i},float4(1,127.999,1600,1337))));
    '''
with tempfile.TemporaryDirectory() as path:
    path = Path(path)
    (path / "r.hlsl").write_text(shader + "}", encoding="utf-8")
    subprocess.run([os.environ.get("DXC", "dxc"), "-E", "main", "-T", "cs_6_0", "-WX", "-O3", "-I",
                    ROOT / "shader/hlsl", "-Fo", path / "r.dxil", "-Fc", path / "r.ll", path / "r.hlsl"], check=True)
    asm = (path / "r.ll").read_text(encoding="utf-8")
    rows = {}
    for index, data in re.findall(r"@dx\.op\.bufferStore\.i32\(.*?i32 (\d+), i32 0, (.*?), i8 15\)", asm):
        bits = [int(x) & 0xffffffff for x in re.findall(r"i32 (-?\d+)", data)]
        rows[int(index)] = struct.unpack("<4f", struct.pack("<4I", *bits))
assert len(rows) == len(points)*2
changes = [0]*3
for i in range(len(points)):
    a,b,c,d = rows[2*i]
    t,seed,scales,near = rows[2*i+1]
    assert 0 <= a < d < b == 1.0 and a == c
    assert abs(d-(1-.18*(1-a))) < 2.e-7 and abs(near-a)<.001
    for j,value in enumerate((t,seed,scales)):
        assert 0<=value<=1
        changes[j] += abs(a-value)>1.e-4
assert min(changes)>30, changes
print(f"Cloud Gaussian noise: {len(points)*2} folded records; erosion bounds, exact zero/loop, time/seed/scale changes {changes}.")
