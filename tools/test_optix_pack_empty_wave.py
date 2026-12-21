"""Differential-test the D3D12 OptiX Pack shader (not the CUDA denoiser) on real software Vulkan.
Set DXC, VULKAN_INCLUDE, VK_ICD_FILENAMES as needed; --bench times only the original/optimized Pack passes.
"""
import argparse
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--bench", action="store_true")
    args = ap.parse_args()
    with tempfile.TemporaryDirectory(prefix="optix-pack-") as tmp:
        wd = Path(tmp)
        def run(*cmd):
            subprocess.run(list(map(str, cmd)), cwd=wd, check=True,
                           env={**os.environ, "XDG_CACHE_HOME":str(wd/"cache")})
        cxx = os.environ.get("CXX","c++")
        dxc = os.environ.get("DXC","dxc")
        # Exercise the exact production selection block for all capability and PSO failures.
        host=(ROOT/"source/rendering/optixdenoiser.cpp").read_text()
        assert host.index("if (!OptixInterop::Initialize(device))") < host.index("const D3D_SHADER_MACRO waveDefines")
        selection=host[host.index("    D3D12_FEATURE_DATA_D3D12_OPTIONS1 options{};"):]
        selection=selection[:selection.index('\n}')]
        (wd/"select.cpp").write_text("""
#include <cassert>
#include <string>
#define SUCCEEDED(x) ((x)>=0)
#define D3D12_FEATURE_D3D12_OPTIONS1 1
struct D3D12_FEATURE_DATA_D3D12_OPTIONS1 { bool WaveOps; };
struct D3D_SHADER_MACRO { const char* Name; const char* Definition; };
struct Device {
    bool query,cap;
    int CheckFeatureSupport(int,D3D12_FEATURE_DATA_D3D12_OPTIONS1* opt,unsigned) {
        opt->WaveOps=cap; return query?0:-1;
    }
};
bool select(Device* device,bool optionalOk,bool baseOk,bool unpackOk,std::string& calls) {
    int g_Pack=1,g_Unpack=2;
    auto compile=[&](std::string name,int dst,const D3D_SHADER_MACRO* defs=nullptr) {
        if (defs) {
            assert(name=="Pack" && dst==1 && std::string(defs[0].Name)=="OPTIX_PACK_EMPTY_WAVE");
            assert(std::string(defs[0].Definition)=="1" && !defs[1].Name);
            calls+="w"; return optionalOk;
        }
        if (name=="Pack") {assert(dst==1);calls+="b";return baseOk;}
        assert(name=="Unpack" && dst==2);calls+="u";return unpackOk;
    };
""" +selection+ """
}
int main() {
    for(unsigned mask=0;mask<32;++mask) {
        Device dev{bool(mask&1),bool(mask&2)}; bool wave=mask&4,base=mask&8,unpack=mask&16;
        std::string calls,expected;
        if(dev.query && dev.cap)expected+="w";
        bool useWave=dev.query && dev.cap && wave;
        if(!useWave)expected+="b";
        if(useWave || base)expected+="u";
        assert(select(&dev,wave,base,unpack,calls)==((useWave || base)&&unpack));
        assert(calls==expected);
    }
}
""")
        run(cxx,"-std=c++17","-O2","-Wall","-Wextra","-Werror","select.cpp","-o","select")
        run(wd/"select")
        shader=(ROOT/"shader/hlsl/OptixDenoiserCS.hlsl").read_text()
        declarations=shader[:shader.index("[numthreads")]
        old=declarations+(ROOT/"tools/optix_pack_reference.hlsli").read_text()
        for tag, src, defs in (("old",old,()),("base",shader,()),("wave",shader,("-DOPTIX_PACK_EMPTY_WAVE=1",))):
            if tag!="old":
                run(dxc,"-T","cs_6_5","-E","Pack","-HV","2021","-Ges","-WX","-O3",*defs,
                    ROOT/"shader/hlsl/OptixDenoiserCS.hlsl","-Fo","prod.dxil","-Fc","prod.ll")
                asm=(wd/"prod.ll").read_text()
                assert ("call i1 @dx.op.waveAnyTrue" in asm) == (tag=="wave")
            for inst in (False,True):
                s=src
                s=s.replace("RWStructuredBuffer<float4> SharedOutput :","[[vk::binding(4)]] RWStructuredBuffer<float4> SharedOutput :")
                if inst:
                    j=s.index("[numthreads")
                    s=s[:j]+"""[[vk::binding(5)]] RWStructuredBuffer<uint> Counts : register(u2);
float4 ReadSignal(int3 v,uint i) { Counts[i]+=1; return NoisyRadiance.Load(v); }
float4 ReadNormal(int3 v,uint i) { Counts[i]+=1; return SceneNormal.Load(v); }
"""+s[j:].replace("NoisyRadiance.Load(int3(id.xy, 0))","ReadSignal(int3(id.xy, 0), index)").replace(
                        "SceneNormal.Load(int3(id.xy, 0))","ReadNormal(int3(id.xy, 0), index)")
                (wd/"probe.hlsl").write_text(s)
                run(dxc,"-T","cs_6_5","-E","Pack","-HV","2021","-Ges","-WX","-O3",*defs,
                    "-fvk-use-dx-layout","-spirv","-fspv-target-env=vulkan1.2","-fvk-t-shift",1,0,
                    "probe.hlsl","-Fo",tag+("Count" if inst else "")+".spv")
        h=(ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        for a,b in (
            ("class Harness {","struct Harness {"),("LayoutBinding, 7>","LayoutBinding, 6>"),
            ("binding == 0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER",
             "binding==0 ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : binding<4 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER"),
            ("{{Kind(0), 1}, {Kind(1), 6}}","{{Kind(0),1},{Kind(1),3},{Kind(4),2}}"),
            ("dp.poolSizeCount = 2;","dp.poolSizeCount = 3;"),
        ):
            assert h.count(a)==1
            h=h.replace(a,b)
        (wd/"harness.inc").write_text(h)
        im=(ROOT/"tools/bloom_view_visibility_vulkan.cpp").read_text()
        (wd/"image.inc").write_text(im[im.index("using U ="):im.index("int main(")])
        run(cxx,"-std=c++17","-O2","-Wall","-Wextra","-Werror","-pedantic",
            "-I"+os.environ.get("VULKAN_INCLUDE","/usr/include"),"-I"+str(ROOT/"source"),"-I"+str(wd),
            ROOT/"tools/optix_pack_empty_wave_vulkan.cpp","-l:libvulkan.so.1","-o","run")
        run(wd/"run",*(["--bench"] if args.bench else []))

if __name__=="__main__":
    main()
