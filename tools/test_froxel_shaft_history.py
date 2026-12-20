"""Stationary shaft sharpness and the bounds of froxel history (DXC required).

Runs the production reprojection helper, including both camera projections, as
constant-folded HLSL probes. A scalar 1-D fixture compares a narrow stationary
light band over 120 frames. On Linux add --vulkan to repeat the experiment on
a CPU Vulkan 1.2 ICD (VULKAN_INCLUDE can select headers). These checks do not
measure engine FPS.
"""
import math
import os
import re
import shutil
import subprocess
import tempfile
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader/hlsl"


def hash01(value):
    value = ((value ^ (value >> 16)) * 0x7feb352d) & 0xffffffff
    value = ((value ^ (value >> 15)) * 0x846ca68b) & 0xffffffff
    return ((value ^ (value >> 16)) >> 8) / 16777216.0


def compare_band():
    n = 64
    near, far = 0.5, 100.0
    scale = math.log2(far / near)
    bounds = [0.0] + [near * 2 ** (i * scale / n) for i in range(1, n + 1)]
    centers = [(a + b) * 0.5 for a, b in zip(bounds, bounds[1:])]
    current = [float(i == n // 2) for i in range(n)]
    old, new = current[:], current[:]

    def sample(samples, k):
        k = max(0.0, min(n - 1, k))
        i = int(k)
        return samples[i] + (samples[min(n - 1, i + 1)] - samples[i]) * (k - i)

    for frame in range(120):
        a, b = [], []
        for i, c in enumerate(centers):
            jitter = (frame * .618034 + hash01(130 + 977 * 32 + i * 104729)) % 1
            d = bounds[i] + (bounds[i + 1] - bounds[i]) * jitter
            prior = math.log2(max(d, near) / near) * n / scale - .5
            ix = ((c - centers[0]) / (centers[1] - centers[0]) if c <= centers[1]
                  else 1 + math.log2(c / centers[1]) * n / scale)
            a.append(.1 * current[i] + .9 * sample(old, prior))
            b.append(.1 * current[i] + .9 * sample(new, ix))
        old, new = a, b
    peak = n // 2
    assert old[peak] < .65 and old[peak - 1] > .04
    assert abs(new[peak] - 1) < 1e-9 and max(new[:peak] + new[peak + 1:]) < 1e-9
    print(f"Static one-slice band, 120 frames, weight .9: peak {old[peak]:.6f} -> {new[peak]:.6f}; "
          f"adjacent {old[peak - 1]:.6f} -> {new[peak - 1]:.6f} (1-D reference)")


PREFIX = r"""
static float4x4 PrevViewProjection;
static float4 PrevCameraPosition, FogDepth, FroxelHistoryGrid;
static uint4 FroxelExtent;
RWTexture2D<uint> Result;
"""
# Rotated cameras: local +Z looks along world +X, +X along world -Z.
SETUP = r"""
void Setup(bool ortho, bool rotated, float nearDist, float farDist, uint slices)
{
    float3 cam = float3(2, 3, -4);
    PrevCameraPosition = float4(cam, 1);
    float4x4 view = rotated
        ? float4x4(0,0,1,0, 0,1,0,0, -1,0,0,0, cam.z,-cam.y,-cam.x,1)
        : float4x4(1,0,0,0, 0,1,0,0, 0,0,1,0, -cam.x,-cam.y,-cam.z,1);
    float4x4 projection = ortho
        ? float4x4(0.2,0,0,0, 0,0.25,0,0, 0,0,-.001,0, 0,0,1,1)
        : float4x4(1,0,0,0, 0,1,0,0, 0,0,0,1, 0,0,.1,0);
    PrevViewProjection = mul(view, projection);
    FogDepth = float4(nearDist, farDist, log2(farDist / nearDist), .9);
    FroxelExtent = uint4(80,45,slices,0);
    float invOctave = slices / FogDepth.z;
    float ratio = exp2(1 / invOctave);
    float c0 = nearDist * ratio * .5;
    float c1 = c0 * (1 + ratio);
    FroxelHistoryGrid = float4(c0,c1,1 / (c1 - c0), invOctave);
}
uint Probe(bool ortho, bool rotated, float3 local, bool valid, float2 expectedUv, float iz)
{
    float3 offset = rotated ? float3(local.z,local.y,-local.x) : local;
    float3 uvw;
    bool found = TryFroxelHistory(PrevCameraPosition.xyz + offset, uvw);
    if (found != valid) return 1;
    if (!found) return 0;
    return any(abs(uvw.xy - expectedUv) > .00005) || abs(uvw.z * FroxelExtent.z - iz) > .001;
}
"""
# Compile as per-fixture DXIL so regressions cannot be hidden by a test-only
# branch. Dynamic output UAV prevents dead-code elimination.
def validate(dxc, work, function):
    count = 0
    for ortho in (False, True):
        for rotated in (False, True):
            for n, near, far in ((16, .5, 100.), (64, .05, 3000.), (128, 2., 75.)):
                osel, rsel = str(ortho).lower(), str(rotated).lower()
                lines = ["[numthreads(1,1,1)] void Check() {", f"Setup({osel},{rsel},{near},{far},{n});", "uint fail = 0;"]
                def probe(local, valid, uv=(0., 0.), iz=0.):
                    nonlocal count
                    lines.append(f"fail += Probe({osel},{rsel},float3({local[0]:.12g},{local[1]:.12g},{local[2]:.12g}),"
                                 f"{str(valid).lower()},float2({uv[0]:.12g},{uv[1]:.12g}),{iz:.12g});")
                    count += 1
                # Oblique rays must use physical distance for perspective and
                # signed axial distance (irrespective of lateral offset) for ortho.
                def at(d, iz):
                    local = (1.5, -1., d) if ortho else (.3 * d, -.4 * d, math.sqrt(.75) * d)
                    uv = (.65, .625) if ortho else (.5 + .15/math.sqrt(.75), .5 + .2/math.sqrt(.75))
                    probe(local, True, uv, iz)
                bounds = [0.] + [near*(far/near)**(i/n) for i in range(1, n+1)]
                centers = [(a+b)*.5 for a,b in zip(bounds, bounds[1:])]
                for i in sorted({0, 1, 2, 3, n//2, n-2, n-1}):
                    at(centers[i], i+.5)
                at(.5*(centers[0]+centers[1]), 1.)
                at(math.sqrt(centers[1]*centers[2]), 2.)
                probe((0,0,far*1.01), False)
                probe((0,0,-.2), False)
                probe((15,0,2), False)
                if ortho:
                    probe((0,0,0), True, (.5,.5), .5)
                lines += ["Result[uint2(0,0)] = fail;", "}"]
                f = work/"history.hlsl"
                f.write_text(PREFIX+function+SETUP+"\n".join(lines), encoding="utf-8")
                out = work/"history.ll"
                subprocess.run([dxc,"-E","Check","-T","cs_6_0","-O3","-Ges","-WX","-Fo",work/"h.dxil",
                                "-Fc",out,f], check=True)
                call = next(line for line in out.read_text().splitlines() if "call void @dx.op.textureStore" in line)
                assert "i32 undef, i32 0," in call, (ortho,rotated,n,call)
    print(f"{count} production HLSL reprojection probes passed (DXC constant-fold)")


def verify_vulkan_band(dxc, work, function, shader):
    """Dispatch 64 depth lanes x 120 frames on oblique, still views (software GPU).
    The only stand-in for the history Texture3D is a linearly filtered shared
    array along Z: each ray has a separate constant-in-XY light field.
    """
    import array
    hash_source = re.search(r"^float Hash\(.*?^\}", shader, re.M | re.S)[0]
    body = r"""
RWStructuredBuffer<float2> Output : register(u0);
groupshared float2 columns[64];
[numthreads(64,1,1)] void main(uint lane : SV_GroupIndex, uint3 group : SV_GroupID)
{
    bool ortho = (group.x & 1) != 0, rotated = (group.x & 2) != 0;
    const float n = 64.0, depth0 = .5, depth1 = 100;
    Setup(ortho, rotated, depth0, depth1, 64);
    float f = (group.x / 4 + .5f) / 8;
    float3 ray = normalize(float3(.22 * f, -.3*f, 1));
    float lo = lane == 0 ? 0 : depth0*exp2(lane*FogDepth.z/n);
    float hi = depth0*exp2((lane+1)*FogDepth.z/n);
    float center = (lo + hi) * .5;
    float3 local = ortho ? float3(f, -.75*f, center) : ray*center;
    float3 world = PrevCameraPosition.xyz + (rotated ? float3(local.z,local.y,-local.x) : local);
    float3 uvw; bool valid = TryFroxelHistory(world,uvw);
    float newIx = valid ? clamp(uvw.z*n - .5f,0.f,63.f) : lane;
    float current = lane == 32 ? 1 : 0;
    columns[lane] = current.xx;
    // All lanes of this group represent one shaft frozen in space.
    for(uint t = 0; t < 120; ++t) {
        GroupMemoryBarrierWithGroupSync();
        float jitter = frac(t*.618034f + Hash(130u + 977u*32u + lane*104729u + group.x));
        float d = lerp(lo,hi,jitter);
        float oldIx = clamp(log2(max(d,depth0)/depth0) * n / FogDepth.z - .5,0,63);
        uint o = (uint)oldIx, a = (uint)newIx;
        float oldT = lerp(columns[o].x,columns[min(63u,o+1u)].x,frac(oldIx));
        float newT = lerp(columns[a].y,columns[min(63u,a+1u)].y,frac(newIx));
        GroupMemoryBarrierWithGroupSync();
        columns[lane] = lerp(current.xx,float2(oldT,newT),.9f);
    }
    GroupMemoryBarrierWithGroupSync();
    Output[group.x*64u+lane] = columns[lane];
}
"""
    (work/"band.hlsl").write_text(PREFIX.split("RWTexture2D")[0] + function + SETUP.split("uint Probe")[0] +
                                  hash_source + "\n" + body, encoding="utf-8")
    subprocess.run([dxc,"-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout",
                    "-fvk-u-shift","4","0","-T","cs_6_0","-E","main","-Ges","-WX","-O3",
                    "-Fo",work/"band.spv",work/"band.hlsl"],check=True)
    shared = (ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text(encoding="utf-8")
    (work/"harness.inc").write_text(shared[:shared.index("int main() {")], encoding="utf-8")
    (work/"run.cpp").write_text(r'''#include "harness.inc"
int main() {
    Harness h; h.Init(); Buffer data; h.Alloc(data,32u*64u*8u); h.Bind(4,data);
    auto p=h.Compile("band.spv","main"); h.Dispatch({{p,32}});
    std::ofstream raw("profile.bin",std::ios::binary);
    raw.write(reinterpret_cast<const char*>(data.data),static_cast<std::streamsize>(data.size));
    return raw.good()?0:1;
}
''',encoding="utf-8")
    subprocess.run([os.environ.get("CXX","c++"),"-std=c++17","-O2","-Wall","-Wextra","-Werror",
                    "-I",os.environ.get("VULKAN_INCLUDE","/usr/include"),"-I",str(ROOT/"source"),"run.cpp",
                    "-l:libvulkan.so.1","-o","band"],cwd=work,check=True)
    subprocess.run([work/"band"],cwd=work,check=True,env={**os.environ,"XDG_CACHE_HOME":str(work/"cache")})
    data=array.array("f")
    data.frombytes((work/"profile.bin").read_bytes())
    assert len(data)==32*64*2
    old_peaks, new_peaks, new_bleed = [],[],[]
    for i in range(32):
        old,new=data[i*128:(i+1)*128:2],data[i*128+1:(i+1)*128:2]
        old_peaks.append(old[32]); new_peaks.append(new[32])
        new_bleed.append(max(abs(x) for j,x in enumerate(new) if j!=32))
        assert .15<old[32]<.7 and 0.9998<new[32]<1.0001 and new_bleed[-1]<.0002
    print(f"Software Vulkan: 32 static oblique rays x 64 slices x 120 frames; "
          f"peak {min(old_peaks):.6f}..{max(old_peaks):.6f} -> "
          f"{min(new_peaks):.6f}..{max(new_peaks):.6f}, max adjacent leak {max(new_bleed):.7f}")


def test_shaft_history():
    shader = (HLSL/"AdvancedEffectsCS.hlsl").read_text(encoding="utf-8-sig")
    host = (ROOT/"source/rendering/advancedeffects.h").read_text(encoding="utf-8-sig")
    func = re.search(r"^bool TryFroxelHistory\(.*?^\}",shader,re.M|re.S)[0]
    assert "centerWorld = origin + rayDirection * (0.5f * (sliceStart + sliceEnd))" in shader
    assert "TryFroxelHistory(centerWorld, historyUv)" in shader and "lerp(sliceStart, sliceEnd, jitter)" in shader
    assert "PrevCameraPosition.w > 0.5f && FogDepth.w > 0" in shader
    assert (host.index("if (nearDistance != s_PrevFogNear || farDistance != s_PrevFogFar)")
            < host.index("constants.PrevViewProjection = s_FogHistoryValid"))
    assert "XMFLOAT4 LocalExposureParams;\n        XMFLOAT4 FroxelHistoryGrid;" in host
    compare_band()
    dxc = os.environ.get("DXC") or shutil.which("dxc")
    assert dxc, "Set DXC or add the DirectX Shader Compiler to PATH"
    with tempfile.TemporaryDirectory(prefix="shaft_history_") as tmp:
        work = Path(tmp)
        validate(dxc, work, func)
        if '--vulkan' in sys.argv:
            verify_vulkan_band(dxc, work, func, shader)
        for profile, defines in (("cs_6_0",["-DFOG_NO_RAY_QUERY=1"]),("cs_6_5",[])):
            out=work/"entry.ll"
            subprocess.run([dxc,"-T",profile,"-E","FogInject","-HV","2021","-WX","-Ges","-O3","-Zpc",
                            *defines,"-Fo",work/"entry.dxil","-Fc",out,HLSL/"AdvancedEffectsCS.hlsl"],check=True)
            asm = out.read_text()
            assert re.search(r"FroxelHistoryGrid;\s*; Offset:\s*1296",asm), "Check host and shader cbuffer offsets"
    print("FogInject compiled in raster-only and ray-query variants")

if __name__ == "__main__":
    test_shaft_history()
