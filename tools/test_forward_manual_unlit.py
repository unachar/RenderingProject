"""Manual-Unlit branch/output regression; software fragment-shader raster with real quad derivatives.
Exercise the regression boundary, not a substitute for engine lighting or a frame benchmark.
Set FORWARD_UNLIT_BENCH=1 to measure this fixture's fenced draw + readback on a Vulkan CPU ICD.
"""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT / "shader/hlsl"
TOOLS = ROOT / "tools"


def function(src, prefix):
    start = src.index(prefix)
    return src[start:src.index("\n}", start) + 2]


def run():
    f = (SH / "modelshaderPS.hlsl").read_text()
    t = (SH / "ToonLighting.hlsli").read_text()
    c = (SH / "common.hlsl").read_text()
    fast = function(f, "    [branch] if (MaterialMode == 1 && ShaderClass == 10 && MaterialIsTransparent == 0)").split("\n    }", 1)[0]+"\n    }"
    assert f.index("g_PomForwardDepth = AssetParallaxPixelDepth") < f.index("ApplyMaterialGraphSurface(materialGraph")
    assert f.index("ApplyMaterialGraphSurface(materialGraph") < f.index("clip(baseColor.a - (1.0f / 255.0f));") < f.index(fast) < f.index("    float3 surfaceNormal = In.Normal")
    assert f.count("return FinishForwardLegacyColor(baseColor, assetEmissionAO);") == 2
    assert "g_ImpostorAlbedo, 1.0f" in f[:f.index(fast)]
    assert all("int "+key+";" in c for key in ("MaterialMode","ShaderClass","MaterialIsTransparent"))
    assert "Unlit = 10," in (ROOT / "source/ecs/componentmanager.h").read_text()
    assert "output.HardwareDepth = min(g_PomForwardDepth, In.Position.z);" in f
    helper = function(f, "float4 FinishForwardLegacyColor(")
    classes = f[f.index("    bool transparent = IsMaterialClassForward("):f.index("#ifdef POM_HAS_MAIN_LIGHT",f.index("    bool transparent = IsMaterialClassForward("))]
    forward_out=f[f.index("    float alpha = saturate(premultiplied.a);",f.index("ForwardOutput main(")):f.index("    output.HardwareDepth = min(g_PomForwardDepth")]
    forward_out=forward_out.replace("    float3 viewOffset = (In.WorldPos - SurfaceCameraOriginCommon(In.WorldPos, CameraPos)) / 200.0f;",
                                    "    float3 viewOffset = (In.WorldPos - float3(29.f,12.f,-91.f)) / 200.0f;")
    assert "output.Accumulation =" in forward_out and "viewOffset = " in forward_out
    header = """
#include "ProceduralTexture.hlsli"
cbuffer TestView : register(b0) { uint MaterialMode, ShaderClass, MaterialIsTransparent, Scenario; }
struct Input {float4 Position:SV_Position;float2 TexCoord:TEXCOORD0;};
struct I {float3 WorldPos;};
struct Output {float4 Color:SV_Target0;float4 Accumulation:SV_Target1;float RasterDepth:SV_Target2;
float4 Revealage:SV_Target3;float4 Work:SV_Target4;float4 Witness:SV_Target5;float HardwareDepth:SV_Depth;};
static float gNormalSetup;
""" + function(c,"float3 SafeNormalizeCommon(") + function(c,"float3 ApplyNormalMapCommon(") + function(t,"bool IsLiveToonEyeClass(") + function(t,"bool IsLiveToonClass(") + function(t,"float ResolveLiveToonMaterialClass(") + function(f,"float IsMaterialClassForward(") + helper
    template = """
float4 Probe(float2 uv,float3 wp,float4 baseColor,float4 assetEmissionAO,float vertexClass)
{
    float materialPartId=MaterialMode==1?ResolveLiveToonMaterialClass(vertexClass,(float)ShaderClass):max(vertexClass,0);
    materialPartId-=step(100.f,materialPartId)*100.f;
    clip(baseColor.a - (1.0f / 255.0f));
    @GUARD@
    // Real production noise slope and derivative-based tangent frame; no counter depends on their values.
    float3 surfaceNormal=float3(0,0,1);
    if ((Scenario&1u)!=0u) {
        gNormalSetup=1;
        ProceduralTexture::Parameters p=(ProceduralTexture::Parameters)0;
        p.Width=128;p.Height=128;p.Kind=5;p.Frequency=4;p.Contrast=1;p.BricksX=11;p.BricksY=7;p.Mortar=.1;
        const float2 e=max(max(abs(ddx(uv)),abs(ddy(uv))),.00001f.xx);
        float2 s=ProceduralTexture::Slope(p,uv,e)*.04f;
        surfaceNormal=ApplyNormalMapCommon(surfaceNormal,wp,uv,normalize(float3(-s.x,s.y,1)));
    }
    float shaderClass=materialPartId;
@CLASS@
    // The lit families are controls for routing and derivatives, not a model of full engine lighting.
    if(transparent || shadow || lit || pbr || brdf || btdf || bsdf || IsLiveToonClass(shaderClass))
        baseColor.rgb+=surfaceNormal*(.15f+.15f*shaderClass);
@FINAL@
}
Output main(Input inp){
    const uint2 id=(uint2)inp.Position.xy;
    const float2 uv=inp.TexCoord;
    I In; In.WorldPos=float3(uv,float((id.x^id.y)%53)/64.f);
    float4 baseColor=float4(uv.x*.8f-.2f,uv.y*8.f,float(id.x%19u)*.524f,1);
    if((Scenario&2u)!=0u) baseColor.a=id.x%5u==0?.001f:id.x%5u==1?1.f/255.f:saturate(float(id.y%29u)/22.f);
    float4 assetEmissionAO=float4(uv.x, uv.y*.25f, .125f, float(id.x%7u)/6.f);
    if((Scenario&4u)!=0u){ // Supplied outputs of a graph, including emissive HDR and alpha.
        baseColor.b=3.25f*uv.x;baseColor.a=saturate(baseColor.a*.65f);assetEmissionAO=float4(13.f,-.3f,2.f,.45f);
    }
    float depth=min(.95f,.03f+uv.y*.80f+.01f*uv.x);
    float part=float((id.x+3u*id.y)%19u) + ((id.y&1u)!=0u?100.f:0.f);
    float4 premultiplied=Probe(uv,In.WorldPos,baseColor,assetEmissionAO,part);
    Output output;
    output.Color=premultiplied;
@OUT@
    output.RasterDepth=depth;output.HardwareDepth=depth;
    output.Work=float4(gNormalSetup,0,0,1);output.Witness=float4(baseColor.a,uv,1);return output;
}
""".replace("@OUT@",forward_out).replace("@CLASS@",classes)
    old_final = "    baseColor.rgb = baseColor.rgb * assetEmissionAO.a + assetEmissionAO.rgb;\n    baseColor.rgb *= baseColor.a;\n    return baseColor;"
    dxc=os.environ.get("DXC","dxc")
    with tempfile.TemporaryDirectory(prefix="forward-unlit-") as tmp:
        wd=Path(tmp)
        def exe(*args):
            subprocess.run(list(map(str,args)),cwd=wd,env={**os.environ,"XDG_CACHE_HOME":str(wd/"cache")},check=True)
        for name,guard,tail in (("before","",old_final),("after",fast,"    return FinishForwardLegacyColor(baseColor, assetEmissionAO);")):
            src=wd/(name+".hlsl")
            src.write_text(header+template.replace("@GUARD@",guard).replace("@FINAL@",tail))
            opts=["-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout","-Ges","-WX","-O3","-Gis","-E","main","-I",SH]
            exe(dxc,*opts,"-T","ps_6_0",src,"-Fo",name+".spv")
        exe(dxc,*opts,"-T","vs_6_0",SH/"postProcessVS.hlsl","-Fo","screen.spv")
        raster=(TOOLS/"test_field_fullscreen_vulkan.cpp").read_text()
        harness=raster[:raster.index("Constants Camera(")]
        harness=harness.replace("void Init() {","void Init(const char* ps) {").replace('Shader("sphere.spv")','Shader(ps)')
        assert "Shader(ps)" in harness
        # Use RGBA32F for HDR, premultiplication, OIT and transmittance: compare all bits, not 8-bit display values.
        a=harness.index("constexpr std::array<VkFormat,7>")
        b=harness.index("constexpr float OpenDepth",a)
        harness=harness[:a]+"""constexpr std::array<VkFormat,7> Formats{VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_R32G32B32A32_SFLOAT,VK_FORMAT_D32_SFLOAT};
constexpr std::array<unsigned,7> Bpp{16,16,4,16,16,16,4};
""" +harness[b:]
        harness=harness.replace("Mat Transposed(","[[maybe_unused]] Mat Transposed(")
        harness=harness.replace("W=24,H=20","W=64,H=48")
        (wd/"harness.inc").write_text(harness+"\n}\n")
        exe(os.environ.get("CXX","c++"),"-std=c++17","-O2","-Wall","-Wextra","-Werror","-I",wd,"-I",os.environ.get("VULKAN_INCLUDE","/usr/include"),TOOLS/"forward_manual_unlit_raster.cpp","-l:libvulkan.so.1","-o","raster")
        exe(wd/"raster")


if __name__=="__main__":
    run()
