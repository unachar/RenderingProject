"""Actual production SPIR-V on Vulkan CPU vs 2,048 midpoint samples of the point field per ray.

Linux dependencies and environment: DXC, CXX, VULKAN_INCLUDE, VK_DRIVER_FILES
as in tools/test_cloud_gaussian4d_vulkan.cpp. This is not an engine render or
an RTX performance measurement. Run python3 tools/test_cloud_gaussian_noise_integral.py.
"""
import math
import os
from pathlib import Path
import statistics
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = r"""
#include "CloudGaussianNoiseIntegral.hlsli"
RWStructuredBuffer<float4> Out : register(u4);
static const uint DenseSamples = 2048;
[numthreads(64,1,1)] void main(uint id:SV_DispatchThreadID) {
    uint caseID=id/3u;
    float4 a=CloudGaussianLanes(CloudGaussianMix(caseID+9089u));
    float4 b=CloudGaussianLanes(CloudGaussianMix(caseID+99223u));
    float4 c=CloudGaussianLanes(CloudGaussianMix(caseID+93011u));
    CloudGaussianLobe l;
    l.center = float3(223,-30,-371);
    l.peak = 0.3+1.7*c.x;
    l.sigma = lerp(float3(35,1.5,35),float3(97,45,85),c.xyz);
    float3 d = normalize(2*a.xyz-1);
    float3 side = normalize(cross(d, abs(d.y) < .8 ? float3(0,1,0) : float3(1,0,0)));
    float3 ortho = cross(side,d);
    float angle=a.w*6.283185307;
    float rho=caseID%11u==0u ? 4.02 : (caseID%7u==0u ? 3.99 : b.x*3.8);
    float3 q = (cos(angle)*side+sin(angle)*ortho)*rho;
    float rayScale=length(d*l.sigma);
    float3 ray=d*l.sigma/rayScale;
    // The test constructs the local closest point and unit local ray, so clip
    // bounds in sigma are known independently of the production line algebra.
    float3 eye=l.center+(q-5*d)*l.sigma;
    float t0=-5,t1=5;
    if (caseID%4u==1u) t1=lerp(-3.8,2.7,b.z);
    if (caseID%4u==2u) t0=lerp(-2.8,3.8,b.w);
    if (caseID%4u==3u) {t0=lerp(-3.0,2.99,b.y);t1=t0+lerp(.025,1.35,b.z);}
    float2 span=(5+float2(t0,t1))*rayScale;
    const float strength = id%3u==0u ? 0 : (id%3u==1u ? .18 : 1);
    // Vary frequencies below and above the production frequency caps.
    float4 shape=float4(lerp(.001,.015,b.x),lerp(.007,.19,b.y),strength,.12);
    float4 gaussian=float4(1,c.y*128,1600,floor(c.z*65535));
    float2 got=CloudGaussianNoiseLine(l,eye,ray,span,shape,gaussian);
    float2 base=CloudGaussianLine(l,eye,ray,span);
    float bound=sqrt(max(0,16-rho*rho));
    float u0=max(-bound,t0), u1=min(bound,t1);
    float2 ref=0;
    if (u1>u0 && rho<4) {
        // Directly evaluate the same point field as CloudMedium. The sample
        // coordinates are not generated from the production quadrature's roots.
        float mass=0,moment=0;
        [loop] for (uint j=0;j<DenseSamples;++j) {
            float u=lerp(u0,u1,(float(j)+.5)/DenseSamples);
            float3 p=l.center+(q+u*d)*l.sigma;
            float w=CloudGaussianDensity(l,p)*CloudGaussianNoiseFactor(l,p,shape,gaussian);
            mass+=w; moment+=u*w;
        }
        if (mass>0) ref=float2(mass*((u1-u0)*rayScale/DenseSamples),(5+moment/mass)*rayScale);
    }
    Out[id*2u]=float4(got,ref);
    Out[id*2u+1u]=float4(base.x,max(0,u1-u0)*rayScale,all(asuint(got)==asuint(base)),span.y);
}
"""
HOST = r"""
int main() {
    try {
        Harness h; h.Init(); Buffer output;
        unsigned count=768;
        h.Alloc(output,count*32); h.Bind(4,output);
        auto pipeline=h.Compile("noise.spv","main");
        h.Dispatch({{pipeline,count/64}});
        std::ofstream out("out.bin",std::ios::binary);
        out.write(reinterpret_cast<const char*>(output.data),count*32);
        return out.good()?0:2;
    } catch(const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
}
"""


def run():
    with tempfile.TemporaryDirectory(prefix="cloud-noise-optics-") as folder:
        work = Path(folder)
        (work / "fixture.hlsl").write_text(HLSL)
        harness = (ROOT / "tools/test_unified_field_software_vulkan.cpp").read_text()
        # Just the common Vulkan harness, not other fixture entry points.
        (work / "test.cpp").write_text(harness[:harness.index("int main() {")] + HOST)
        subprocess.run([os.getenv("DXC", "dxc"), "-I", str(ROOT / "shader/hlsl"),
                        "-E", "main", "-T", "cs_6_0", "-O3", "-WX", "-Ges", "-spirv",
                        "-fspv-target-env=vulkan1.2", "-Fo", "noise.spv", "fixture.hlsl"],
                       cwd=work, check=True)
        subprocess.run([os.getenv("CXX","c++"), "-std=c++20", "-O2", "-I",
                        os.getenv("VULKAN_INCLUDE", "/usr/include"), "-I", str(ROOT / "source"),
                        "test.cpp", "-l:libvulkan.so.1", "-o", "test"], cwd=work, check=True)
        subprocess.run([str(work / "test")], cwd=work, check=True,
                       env={**os.environ, "XDG_CACHE_HOME": str(work / "cache")})
        rows = list(struct.iter_unpack("<8f",(work/"out.bin").read_bytes()))
    assert len(rows)==768
    for strength in range(3):
        masses, means, abs_mass, envelope = [], [], [], []
        for i in range(strength,len(rows),3):
            mass, mean, dense, depth, base, chord, old_exact, clip = rows[i]
            assert all(map(math.isfinite, rows[i])) and 0 <= mass <= base * 1.000002, (i,rows[i])
            if strength==0: assert old_exact, (i,"disabled result differs",rows[i])
            if not dense:
                assert mass==mean==0, (i,"empty ray",rows[i])
                continue
            assert 0 < mass and 0 <= mean <= clip, (i,rows[i])
            abs_mass.append(abs(mass-dense))
            masses.append(abs_mass[-1]/dense)
            envelope.append(abs_mass[-1]/base)
            means.append(abs(mean-depth)/chord)
        print(f"strength {(0,.18,1)[strength]}: {len(masses)} non-empty/256, "
              f"mass rel. max {max(masses):.3%}, mean {statistics.mean(masses):.3%}; "
              f"absolute mass error max {max(abs_mass):.6g} (density × world units); "
              f"error vs clean envelope max {max(envelope):.3%}; "
              f"centroid error max {max(means):.3%} of clipped chord")
        # A high-contrast noisy field is approximate; do not claim exact depth.
        assert max(masses)<(.003,.02,.12)[strength] and max(means)<(.003,.012,.06)[strength]
    print("PASS: 768 paths vs dense production point field on Vulkan CPU.")


if __name__ == "__main__":
    run()
