"""Differentially test the full-resolution DOF geometry tile and its baseline PSO.
Set DXC/VULKAN_INCLUDE/VK_ICD_FILENAMES for a software Vulkan device. --bench
times only the lens dispatch; it does not measure an engine frame or RTX.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[1]
SH = ROOT/"shader/hlsl"
SRC = SH/"AdvancedEffectsCS.hlsl"


def main():
    ap=argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--bench", action="store_true")
    ap.add_argument("--reference",type=Path,help="Optionally compare with a pre-change AdvancedEffectsCS.hlsl")
    args=ap.parse_args()
    host=(ROOT/"source/rendering/advancedeffects.h").read_text()
    assert "UploadConstants(slot, lightCount, fog, gasOnly, exposure, motionBlur, dof, dofRadius);" in host
    assert "const float dofRadius = EffectiveDofRadius();" in host and "const bool tiled = UseTiledDof(dofRadius);" in host
    assert "s_DepthOfField.Reset();\n        s_DofTiled.Reset();" in host
    assert host.index("        InitializeOptionalTiledDof();") < host.index("        s_Available = true;")
    ns={"m":"http://schemas.microsoft.com/developer/msbuild/2003"}
    proj=ET.parse(ROOT/"DirectX12.vcxproj"); spec=[item for item in proj.findall(".//m:DxcShader",ns)
        if item.attrib.get("Include")==r"shader\hlsl\AdvancedEffectsCS.hlsl"]
    assert len(spec)==1 and spec[0].find("m:EntryPointName",ns).text=="DepthOfFieldTiled"
    assert spec[0].find("m:OutputName",ns).text=="DofCooperativeGeometryCS"
    assert "FOG_NO_RAY_QUERY=1" in spec[0].find("m:PreprocessorDefinitions",ns).text
    with tempfile.TemporaryDirectory(prefix="dof-geometry-") as tmp:
        wd=Path(tmp)
        def run(*cmd):
            subprocess.run(list(map(str,cmd)),cwd=wd,check=True,
                           env={**os.environ,"XDG_CACHE_HOME":str(wd/"cache")})
        cxx=os.environ.get("CXX","c++")
        dxc=os.environ.get("DXC","dxc")
        start=host.index("    static float EffectiveDofRadius()")
        selector=host[start:host.index("    static HRESULT CompileEffectsShader(",start)]
        (wd/"select.cpp").write_text("""
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#define SUCCEEDED(x) ((x)>=0)
#define FAILED(x) ((x)<0)
using UINT=unsigned;
struct Settings { float MaxBlurPixels;bool ScaleDofWithResolution; } s_Settings;
struct ID3DBlob {void* GetBufferPointer(){return this;}size_t GetBufferSize(){return 8;} } blob;
struct ID3D12PipelineState {} primary,optional;
template<class T> struct ComPtr {
    T* p=nullptr;T* Get() const{return p;}T* operator->(){return p;}
    T** operator&(){return &p;}explicit operator bool() const{return p!=nullptr;}void Reset(){p=nullptr;}
};
ComPtr<ID3D12PipelineState> s_DepthOfField{&primary},s_DofTiled,s_Root{&primary},s_Device{&primary};
struct D3D12_COMPUTE_PIPELINE_STATE_DESC { ID3D12PipelineState* pRootSignature;struct {void* p;size_t z;} CS; };
bool codeOk,psoOk; UINT s_Width,s_Height,loads,creates;
int D3DReadFileToBlob(const wchar_t* name,ID3DBlob** b){
    assert(std::wstring(name)==L"shader/hlsl/build/DofCooperativeGeometryCS.cso");++loads;*b=codeOk?&blob:nullptr;return codeOk?0:-1;
}
struct PersistentPsoCache { static int Compute(ID3D12PipelineState* dev,const D3D12_COMPUTE_PIPELINE_STATE_DESC& d,ComPtr<ID3D12PipelineState>& p) {
    assert(dev==&primary && d.pRootSignature==&primary && d.CS.p==&blob && d.CS.z==8);
    ++creates;p.p=&optional;return psoOk?0:-1; // deliberately dirty failure: must reset
} };
"""+selector+"""
int main(){
    UINT checks=0;
    for(bool c:{false,true})for(bool p:{false,true})for(UINT w:{1u,31u,32u,641u,1920u})
    for(UINT h:{1u,31u,32u,359u,1080u,2160u})for(bool scale:{false,true}){
        codeOk=c;psoOk=p;loads=creates=0;s_DofTiled.Reset();s_Width=w;s_Height=h;
        InitializeOptionalTiledDof();
        for(float authored:{48.f,13.f,std::nextafter(12.f,13.f),12.f,8.f,4.f,1.f,0.f,-3.f,NAN,INFINITY,49.f}){
            s_Settings={authored,scale};
            float radius=std::clamp(authored,1.f,48.f);
            if(scale)radius*=float(h)/1080.f;
            float actual=EffectiveDofRadius();assert(actual==radius || (std::isnan(actual)&&std::isnan(radius)));
            bool eligible=radius>0.f && radius<=12.f && w>=32 && h>=32;
            assert(UseTiledDof(actual)==(eligible&&c&&p));
            assert(loads==1 && creates==unsigned(c));
            ++checks;
        }
    }
    std::printf("%u selector cases: radius, view resize, wide/invalid fallback, failed optional PSO.\\n",checks);
}
""")
        run(cxx,"-std=c++17","-O2","-Wall","-Wextra","-Werror","select.cpp","-o","select")
        run(wd/"select")
        src=SRC.read_text()
        compiler=[dxc,"-I",SH,"-O3","-HV","2021","-Ges","-WX"]
        for target,defs in [("cs_6_0",["-DFOG_NO_RAY_QUERY=1"]),("cs_6_5",[])]:
            for entry in ["DepthOfField","DepthOfFieldTiled","DofHalf","UpsampleLens","ResolveHalf"]:
                run(*compiler,"-T",target,"-E",entry,*defs,SRC,"-Fo","prod.dxil","-Fc","prod.ll")
                asm=(wd/"prod.ll").read_text()
                assert ("addrspace(3) global" in asm) == (entry=="DepthOfFieldTiled"),(target,entry)
        for entry in ("DepthOfField","DepthOfFieldTiled"):
            for count in (False, True):
                external=bool(entry=="DepthOfField" and args.reference)
                text=args.reference.read_text() if external else src
                binds=["cbuffer AdvancedConstants","Texture2D<float> SceneDepth :","Texture2D<float4> PostB :",
                       "Texture2D<float4> HalfResolveInput :","RWTexture2D<float4> PostAOut :","cbuffer HalfLensConstants"]
                for i,decl in enumerate(binds):
                    assert text.count(decl)==1
                    text=text.replace(decl,f"[[vk::binding({i})]] "+decl)
                if count:
                    decl="float CircleOfConfusion(float2 uv, float depth)\n{"
                    assert text.count(decl)==1
                    text=text.replace(decl,"static uint CoCEvaluations = 0;\n"+decl+"\n    ++CoCEvaluations;")
                    text+="\n[[vk::binding(6)]] RWStructuredBuffer<uint> Work : register(u29);\n"
                    call=f"{entry}(id,group,lane);" if entry=="DepthOfFieldTiled" else f"{entry}(id);"
                    group="16,16" if entry=="DepthOfFieldTiled" else "8,8"
                    text+="[numthreads("+group+",1)] void Count(uint3 id:SV_DispatchThreadID,uint3 group:SV_GroupID,uint lane:SV_GroupIndex){\n"
                    text+=call+"\n    Work[id.y*((Extent.x+15)/16*16)+id.x]=CoCEvaluations;\n}\n"
                (wd/"test.hlsl").write_text(text)
                run(*compiler,"-T","cs_6_5","-E","Count" if count else entry,"-DFOG_NO_RAY_QUERY=1","-spirv",
                    "-fspv-target-env=vulkan1.2","-fvk-use-dx-layout","test.hlsl","-Fo",entry+("Count" if count else "")+".spv")
        h=(ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        for old,new in [
            ("class Harness {","struct Harness {"),
            ("binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER",
             "binding==0 || binding==5 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding<4 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : "
             "binding==4 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER"),
            ("{{Kind(0), 1}, {Kind(1), 6}}","{{Kind(0),2},{Kind(1),3},{Kind(4),1},{Kind(6),1}}"),
            ("dp.poolSizeCount = 2;","dp.poolSizeCount = 4;")]:
            assert h.count(old)==1
            h=h.replace(old,new)
        (wd/"harness.inc").write_text(h)
        im=(ROOT/"tools/bloom_view_visibility_vulkan.cpp").read_text()
        (wd/"image.inc").write_text(im[im.index("using U ="):im.index("int main(")])
        run(cxx,"-std=c++17","-O2","-Wall","-Wextra","-Werror","-pedantic",
            "-I"+os.environ.get("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),"-I"+str(wd),
            ROOT/"tools/dof_cooperative_geometry_vulkan.cpp","-l:libvulkan.so.1","-o","run")
        run(wd/"run",*(["--bench"] if args.bench else []))

if __name__=="__main__":
    main()
