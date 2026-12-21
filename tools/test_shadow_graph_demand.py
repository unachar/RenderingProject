"""Run the shipping shadow coverage decisions against an independent conservative VM-call baseline.

DXC, C++20, Vulkan headers/loader and a Vulkan CPU device are required. Set DXC,
VULKAN_INCLUDE and VK_ICD_FILENAMES for nonstandard installations. This dispatch
fixtures asset-mask/base-texture alpha and decoded graph outputs, not the VM itself.
It does not draw the whole engine, measure a hardware frame time or change resources.
"""
import argparse
import array
import os
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
HLSL = ROOT / "shader/hlsl"
SHADER = HLSL / "ShadowMapPS.hlsl"
COUNT = 65536
DXC = os.environ.get("DXC", "dxc")

FIXTURE = r"""
struct AssetMaterialParameters { float4 Surface, BaseColor; uint4 Textures; };
struct MaterialGraphVmInput {
    float FaceSign, DepthSeparation; float3 WorldPos, Normal, CameraPos; float2 PixelPos, UV; float4 VertexColor;
};
struct MaterialGraphVmOutput {
    bool Active; int4 Out0, Out1; float4 BaseColor; float OpacityMask, Opacity;
};
static uint lane, graphCalls, assetCalls, textureCalls, killed;
static float MaterialAlpha, Metallic, Roughness;
static uint UseTexture, MaterialSampler;
static float4 PBRPadding, ObjectBoundsCenter, ObjectBoundsExtents;
static float4x4 World;
static float3 CameraPos;
#define MGSPEC_SURFACE(x) (x)
#define MaterialGraphSetObject(a,b,c,d,e,f)
uint U(uint x) {x ^= x >> 16; x *= 0x21f0aaadu; x ^= x>>15; x*=0x735a2d97u; return x^(x>>15);}
uint draw(uint stream) { return U(lane+0x9e3779b9u*stream); }
float sampleAlpha(uint stream) {
    // Include exact 1/255 and cutoff 1/2, values bracketing them, negative and HDR alpha.
    const float a[12]={-0.5f,0.0f,0.00392f,1.0f/255.0f,0.00393f,0.25f,0.499f,0.5f,0.501f,0.75f,1.0f,1.5f};
    return a[draw(stream)%12];
}
AssetMaterialParameters LoadAssetMaterial(uint ignored) {
    AssetMaterialParameters m=(AssetMaterialParameters)0;
    m.Textures.w=lane&3u;
    m.Surface.z=draw(2)&1u; m.Surface.w=sampleAlpha(3);
    m.BaseColor.a=sampleAlpha(4); return m;
}
uint MaterialGraphProgramSlot(AssetMaterialParameters m) {return (draw(5)&3u)!=0u ? 1u:0u;}
void ApplyAssetMaterial(AssetMaterialParameters m,float2 uv,uint s,inout float4 color,inout float a,
                         inout float b,out float4 emission,uint skip) {
    ++assetCalls; emission=0; killed|=sampleAlpha(6)<m.Surface.w ? 1u:0u;
}
float4 BaseSample() { ++textureCalls; return sampleAlpha(7); }
MaterialGraphVmOutput EvaluateMaterialGraphVm(uint slot,MaterialGraphVmInput input,uint s) {
    ++graphCalls; MaterialGraphVmOutput g=(MaterialGraphVmOutput)0;
    g.Active=(draw(8)&3u)!=0u;
    g.Out0.x=(draw(9)&1u)!=0u ? 0:-1;
    g.Out1.y=(draw(10)&1u)!=0u ? 0:-1;
    g.Out1.z=(draw(11)&1u)!=0u ? 0:-1;
    g.BaseColor.a=sampleAlpha(12);g.Opacity=sampleAlpha(13);g.OpacityMask=sampleAlpha(14);return g;
}
"""
ENTRY = r"""
RWStructuredBuffer<uint4> Results:register(u0);
[numthreads(64,1,1)] void main(uint3 tid:SV_DispatchThreadID) {
    lane=tid.x; MaterialAlpha=sampleAlpha(1); UseTexture=draw(15)&1u;
    PBRPadding=float4(float(int((lane>>2)&7u)-2), sampleAlpha(16), 0, 0);
    runShadow(0,0,1,0,0); Results[lane]=uint4(1u-killed, graphCalls, assetCalls, textureCalls);
}
"""


def fixture(source):
    s = source[source.index("void main("):].replace("void main(", "void runShadow(", 1)
    s = re.sub(r' : (SV_POSITION|TEXCOORD1?|COLOR|NORMAL)\b', '', s)
    s = s.replace("BaseTexture.Sample(MaterialSampler, uv)", "BaseSample()")
    # Compute has no raster discard. Convert each individual clip into a killed lane with early return.
    s = re.sub(r'\bclip\(([^;\n]+)\);', r'if ((\1) < 0) { killed=1; return; }', s)
    s, n = re.subn(r'(\bApplyAssetMaterial\([^;]+;)', r'\1 if(killed!=0) return;', s)
    assert n == 1
    return FIXTURE + s + ENTRY


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--baseline-ref", help="compare the complete production body from this Git revision")
    args = ap.parse_args()
    source = SHADER.read_text(encoding="utf-8-sig")
    if args.baseline_ref:
        before = subprocess.check_output(["git", "show", args.baseline_ref + ":shader/hlsl/ShadowMapPS.hlsl"],
                                         cwd=ROOT).decode("utf-8-sig")
    else:
        # A conservative reference invokes the graph for every present program.
        before,n = re.subn(r'\[branch\] if \([^\n]*MaterialGraphProgramSlot\(material\) != 0u\)',
                          '[branch] if (MaterialGraphProgramSlot(material) != 0u)', source)
        assert n == 1
    with tempfile.TemporaryDirectory() as tmp:
        target=Path(tmp)
        for src,tag in ((before,"before"), (source,"after")):
            ps=target/(tag+".hlsl"); ps.write_text(src,encoding="utf-8")
            subprocess.run([DXC, "-T","ps_6_0","-E","main","-Ges","-WX","-O3","-I",str(HLSL),str(ps),
                            "-Fo",str(target/(tag+".dxil"))],check=True)
            ps.write_text(fixture(src),encoding="utf-8")
            subprocess.run([DXC,"-T","cs_6_0","-E","main","-Ges","-WX","-O3","-spirv",
                            "-fspv-target-env=vulkan1.2","-fvk-bind-register","u0","0","4","0",
                            str(ps),"-Fo",str(target/(tag+".spv"))],check=True)
        harness=(ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("int main() {")[0]
        driver=r"""
int main() {
    Harness h; h.Init(); Buffer out; h.Alloc(out,COUNT*16); h.Bind(4,out);
    for (std::string name: {"before","after"}) {
        auto shader = h.Compile((name+".spv").c_str(),"main"); h.Dispatch({{shader,COUNT/64}});
        std::ofstream file(name+".bin",std::ios::binary);
        file.write(reinterpret_cast<const char*>(out.data),COUNT*16); Require(file.good(),"readback");
    }
}
"""
        cpp=target/"run.cpp"; cpp.write_text(harness+driver.replace("COUNT",str(COUNT)))
        subprocess.run([os.environ.get("CXX","c++"),"-std=c++20","-O2","-I",os.environ.get("VULKAN_INCLUDE","/usr/include"),
                        "-I",str(ROOT/"source"),str(cpp),"-l:libvulkan.so.1","-o",str(target/"run")],check=True)
        subprocess.run([str(target/"run")],cwd=target,env={**os.environ,"XDG_CACHE_HOME":str(target/"cache")},check=True)
        def read(name):
            a=array.array("I"); a.frombytes((target/(name+".bin")).read_bytes()); assert len(a)==COUNT*4; return a
        a,b=read("before"),read("after")
        by_class={}
        for i in range(COUNT):
            surface,mode=i&3, ((i>>2)&7)-2
            old,new=a[4*i:4*i+4],b[4*i:4*i+4]
            assert old[0]==new[0] and old[2:]==new[2:], (i,old,new)
            assert new[1] == (old[1] if surface==1 or (surface==2 and mode==2) else 0), (i,old,new)
            if mode in (1,2):
                bucket=by_class.setdefault((surface,mode),[0,0,0])
                bucket[0]+=old[1]; bucket[1]+=new[1]; bucket[2]+=new[0]
        for (surface,mode),(old,new,live) in sorted(by_class.items()):
            assert old>0 and live>0,(surface,mode)
            print(f"surface {surface}, shadow {mode}: graph evaluations {old} -> {new}, admitted {live}")
        assert 0<sum(b[0::4])<COUNT
        print(f"{COUNT} identical coverage decisions; {sum(a[1::4])} -> {sum(b[1::4])} VM calls; "
              f"{sum(b[2::4])} asset mask evaluations and {sum(b[3::4])} base reads unchanged; strict production PS DXIL x2.")


if __name__ == "__main__":
    main()
