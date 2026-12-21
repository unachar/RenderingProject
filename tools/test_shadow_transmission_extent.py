"""Check peeled shadow SRV/CB contracts and compare production sampling on Vulkan array views.
DXC/VULKAN_INCLUDE select the local toolchain; PEEL_BENCH=1 runs an optional software microbenchmark.
"""
import os
import re
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
TOOLS = ROOT / "tools"
SHADER = ROOT / "shader/hlsl"


def check_host():
    host = (ROOT / "source/rendering/lightingresources.cpp").read_text()
    atlas = (ROOT / "source/rendering/transmittanceshadows.cpp").read_text()
    state = (ROOT / "source/rendering/rendererstate.h").read_text()
    assert 'g_kTRANSMITTANCE_SHADOW_SIZE = RP_SHADOW_TRANSMISSION_EXTENT;' in state
    assert '#include "../../shader/hlsl/ShadowTransmissionLayout.hlsli"' in state
    assert 'constants.ShadowFilterParams.z' not in host
    direct = {p.name for p in SHADER.glob("*.hlsl") if '#include "SurfaceLighting.hlsli"' in p.read_text(errors="replace")}
    assert direct == {"modelshaderPS.hlsl", "DeferredLightingPS.hlsl"}
    for name in direct:
        s=(SHADER/name).read_text()
        assert s.index('#include "ShadowTransmissionLayout.hlsli"') < s.index('#include "SurfaceLighting.hlsli"')
    targets = ET.parse(ROOT/"config/msbuild/MaterialShaders.targets").findall(".//{*}Target")
    consumers = {n.get("Name") for n in targets if "SurfaceLighting.hlsli" in n.get("Inputs","")}
    assert len(consumers)==3 and all("ShadowTransmissionLayout.hlsli" in n.get("Inputs","") for n in targets if n.get("Name") in consumers)
    for file,call in [("scenepasses.cpp","TransmittanceShadows::BindLighting(m_CommandList.Get(), 31, 32)"),
                      ("postprocesspass.cpp","TransmittanceShadows::BindLighting(m_CommandList.Get(), 24, 25)"),
                      ("materialpreview.cpp","SetGraphicsRootConstantBufferView(5, zeroAddress)")]:
        assert call in (ROOT/"source/rendering"/file).read_text()

    assert "constants.ShadowFilterParams.y = TransmittanceShadows::HasCasters() ? 1.0f : 0.0f" in host
    assert re.search(r'Tex2D\(DXGI_FORMAT_R16G16B16A16_FLOAT,\s*g_kTRANSMITTANCE_SHADOW_SIZE,\s*'
                     r'g_kTRANSMITTANCE_SHADOW_SIZE, slices, 1, 1,', atlas)
    for token in ("auto depthDesc = colorDesc;", "srv.Texture2DArray.MipLevels = 1;",
                  "device->CreateShaderResourceView(g_Depth.Get(), &srv,",
                  "if (g_HasCasters && !CreateResources())\n    {\n        g_HasCasters = false;"):
        assert token in atlas


HEADER = r"""
cbuffer Input : register(b0) { float4 ShadowFilterParams; uint4 Mode; };
Texture2DArray<float> ShadowTransmissionDepth : register(t0);
Texture2DArray<float4> ShadowTransmissionTexture : register(t1);
RWStructuredBuffer<uint4> Output : register(u0);
static uint queries, depthLoads, colorLoads, track;
void getDims(out uint w,out uint h,out uint slices) { ++queries; ShadowTransmissionDepth.GetDimensions(w,h,slices); }
uint recordAddr(int4 p) {return asuint(p.x)+65537u*asuint(p.y)+1977326743u*asuint(p.z);}
float readZ(int4 p) {++depthLoads;track=track*16777619u^recordAddr(p); return ShadowTransmissionDepth.Load(p);}
float4 readColor(int4 p) {++colorLoads;track=track*16777619u^(recordAddr(p)+1u); return ShadowTransmissionTexture.Load(p);}
"""

ENTRY = r"""
[numthreads(64,1,1)] void Eval(uint i : SV_DispatchThreadID) {
 uint v=i*747796405u+2891336453u; float2 uv=(float2(v&65535u,v>>16)/65536.f-.01f)*1.03f;
 switch(i%29u){case 0:uv=float2(0,0);break;case 1:uv=float2(1,0);break;case 2:uv=asfloat(0x3f7fffffu);break;
 case 3:uv=float2(-.00001,.5);break;case 4:uv=float2(.5,.5);break;case 5:uv=asfloat(0x80000000u);break;}
 float receiver=asfloat(0x3f000000u+i%3u-1u);if((i&7u)==5u)receiver=.95f;if((i&7u)==6u)receiver=.0001f;
 precise float3 rgb=0;queries=depthLoads=colorLoads=track=0;
 [loop] for (uint l=0;l<Mode.y;++l) [loop] for (uint t=0;t<Mode.x;++t) {
  float2 jitter=t?(.002f*float2(int(t%3u)-1,int(t/3u)-1)):float2(0,0);
  // Opaque comparison can suppress a tap before the transmission function executes.
  if (((v+t+l)&7u)!=0u) rgb+=SampleShadowTransmission(uv+jitter,(i+l)&1u,receiver);
 }
 Output[2u*i]=uint4(asuint(rgb),track);
 Output[2u*i+1u]=uint4(queries,depthLoads,colorLoads,0);
}
"""


def check(wd):
    check_host()
    def run(*args):
        subprocess.run(list(map(str,args)),cwd=wd,check=True,env={**os.environ,"XDG_CACHE_HOME":str(wd/"cache")})
    code = (SHADER / "SurfaceLighting.hlsli").read_text()
    code = code[code.index("float3 SampleShadowTransmission("):].split("\n}",1)[0]+"\n}\n"
    a=code.index("#ifdef RP_SHADOW_TRANSMISSION_EXTENT");b=code.index("    float3 transmission",a)
    old=code[:a]+"""    uint width, height, slices;
    ShadowTransmissionDepth.GetDimensions(width, height, slices);
    int2 pixel = int2(uv * float2(width, height));
"""+code[b:]
    for tag,src in [("old",old),("fallback",code),("fixed",code)]:
        for counts in (0,1):
            hlsl=src
            if counts:
                for original,new in [("ShadowTransmissionDepth.GetDimensions(","getDims("),
                                     ("ShadowTransmissionDepth.Load(","readZ("),
                                     ("ShadowTransmissionTexture.Load(","readColor(")]:
                    hlsl=hlsl.replace(original,new)
            name=tag+str(counts)
            (wd/"kernel.hlsl").write_text(('#include "ShadowTransmissionLayout.hlsli"\n' if tag=="fixed" else "")+HEADER+hlsl+ENTRY)
            args=[os.getenv("DXC","dxc"),"-I",SHADER,"-O3","-WX","-Ges","-HV","2021","-T","cs_6_5","-E","Eval"]
            run(*args,"kernel.hlsl","-Fo",name+".dxil","-Fc",name+".ll")
            if not counts:
                ll=(wd/(name+".ll")).read_text()
                assert ll.count("call %dx.types.Dimensions @dx.op.getDimensions")==(0 if tag=="fixed" else 1)
                assert ll.count("call %dx.types.ResRet.f32 @dx.op.textureLoad")==2
            run(*args,"-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout","-fvk-t-shift","1","0","-fvk-u-shift","4","0",
                "kernel.hlsl","-Fo",name+".spv")
    h=(TOOLS/"test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
    for a,b in [("class Harness {","struct Harness {"),(" : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;",
        " : (binding<=2?VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE:VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);"),
        ("{{Kind(0), 1}, {Kind(1), 6}}","{{Kind(0),1},{Kind(1),2},{Kind(4),4}}"),
        ("dp.poolSizeCount = 2;","dp.poolSizeCount = 3;"),
        ("desc.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT","desc.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT")]:
        assert h.count(a)==1;h=h.replace(a,b)
    (wd/"harness.inc").write_text(h)
    im=(TOOLS/"ssgi_light_history_vulkan.cpp").read_text()
    (wd/"image.inc").write_text(im[im.index("struct Image {"):im.index("struct Params {")])
    run(os.getenv("CXX","c++"),"-std=c++20","-O2","-Wall","-Wextra","-Werror","-I"+str(wd),"-I"+str(SHADER),
        "-I"+os.getenv("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),
        TOOLS/"shadow_transmission_extent_vulkan.cpp","-l:libvulkan.so.1","-o","run")
    run(wd/"run")


def test_transmission_extent():
    with tempfile.TemporaryDirectory(prefix="shadow-transmission-extent-") as t:
        check(Path(t))


if __name__=="__main__":test_transmission_extent()
