"""World-anchored storm event timeline, CPU/HLSL ABI and analytic channel visibility.
Needs C++17, DXC/SPIR-V and the same software Vulkan setup as test_weather_precip_filter.py.
"""
from pathlib import Path
import argparse
import array
import math
import os
import struct
import zlib
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CPP = os.environ.get("CXX", "c++")
CFLAGS = ("-std=c++17", "-Wall", "-Wextra", "-Werror", "-pedantic", "-O2", "-I"+str(ROOT/"source"))

def save_contact(path, frames):
    # Three times across; open on the top row, identical ray bundle occluded below.
    width, height=160,128
    scanlines=bytearray()
    for pane in range(2):
        for y in range(height):
            scanlines.append(0)
            for data in frames:
                for x in range(width):
                    j=4*(pane*width*height+y*width+x)
                    background=(.028,.038,.049) if data[j+3] else (.006,.012,.025)
                    for c in range(3):
                        v=max(0.,data[j+c])+background[c]
                        v=v/(1.+v)
                        scanlines.append(round(255*(12.92*v if v<=.0031308 else 1.055*v**(1./2.4)-.055)))
    def chunk(tag,data):
        return struct.pack(">I",len(data))+tag+data+struct.pack(">I",zlib.crc32(tag+data))
    path.write_bytes(b"\x89PNG\r\n\x1a\n"+chunk(b"IHDR",struct.pack(">IIBBBBB",width*3,height*2,8,2,0,0,0))+
                     chunk(b"tEXt",b"Description\0Software Vulkan diagnostic: leader, return, afterglow. Top unobstructed; bottom foreground occlusion. Not an engine screenshot.")+
                     chunk(b"IDAT",zlib.compress(scanlines))+chunk(b"IEND",b""))

def main():
    args=argparse.ArgumentParser()
    args.add_argument("--image",type=Path,help="optional PNG diagnostic (leader, return, afterglow; with and without a foreground pier)")
    image=args.parse_args().image
    with tempfile.TemporaryDirectory(prefix="weather-lightning-") as tmp:
        wd=Path(tmp)
        def run(*cmd):
            subprocess.run(list(map(str, cmd)), check=True, cwd=wd,
                           env={**os.environ, "XDG_CACHE_HOME":str(wd/"cache")})
        run(CPP, *CFLAGS, ROOT/"tools/weather_lightning_fixture.cpp", "-o", "cpu")
        run(wd/"cpu")
        common = (os.environ.get("DXC","dxc"),"-T","cs_6_0","-E","Probe","-O3","-Ges","-WX","-HV","2021",
                  "-I", ROOT/"shader/hlsl", ROOT/"tools/weather_lightning_probe.hlsl")
        run(*common, "-Fc", "probe.asm", "-Fo", "probe.dxil")
        assert " alloca " not in (wd/"probe.asm").read_text(), "dynamic indexing copied channel array to local memory"
        run(*common, "-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout",
            "-fvk-bind-register","b0","0","0","0","-fvk-bind-register","u1","0","4","0","-Fo","probe.spv")
        run(*[("Frame" if token=="Probe" else token) for token in common], "-spirv","-fspv-target-env=vulkan1.2","-fvk-use-dx-layout",
            "-fvk-bind-register","b0","0","0","0","-fvk-bind-register","u1","0","4","0","-Fo","frame.spv")
        harness=(ROOT/"tools/test_unified_field_software_vulkan.cpp").read_text().split("using V3 =")[0]
        (wd/"vk.cpp").write_text(harness+r"""
#include "science/meteorology/weatherlightning.h"
int main()
{
    using namespace Science::WeatherLightning;
    Harness h; h.Init();
    Buffer in,out; h.Alloc(in,sizeof(StrikeGpu)); h.Bind(0,in);
    h.Alloc(out,256*16); h.Bind(4,out);
    auto pipeline=h.Compile("probe.spv","Probe"); size_t total=0;
    for (uint32_t seed=11;seed<21;++seed)
    {
        Timeline timeline; StrikeGpu bolt{};
        for(int frame=0;frame<1600;++frame)
        {
            timeline.Advance(.005,true,seed,80,-20,-10,680);
            if(timeline.Active()) { bolt=timeline.Pack(80,100,-20); if(bolt.Signal.y>.85) break; }
        }
        Require(bolt.Signal.y>.85,"missed peak");
        std::memcpy(in.data,&bolt,sizeof(bolt)); h.Dispatch({{pipeline,4}});
        auto* rgba=out.As<float>();
        for(uint32_t scenario=0;scenario<12;++scenario)
            for(uint32_t seg=0;seg<18;++seg)
            {
                const auto* v=rgba+4*(18*scenario+seg);
                Require(std::isfinite(v[0]) && v[0]>=0 && v[1]>=v[0] && v[2]>=v[1] && v[2]<10,
                        "nonfinite/unbounded/unexpected tint");
                bool visible=scenario==0 || scenario==6 || scenario==7 || scenario>=9;
                Require(visible ? v[0]>.1 : v[2]==0., "visibility/occlusion failure: "+
                        std::to_string(seed)+"/"+std::to_string(scenario)+"/"+std::to_string(seg));
                ++total;
            }
    }
    Buffer pixels; constexpr unsigned count=2*160*128;
    h.Alloc(pixels,count*16); h.Bind(4,pixels);
    const auto draw=h.Compile("frame.spv","Frame");
    Timeline cine; unsigned stage=0;
    for(int frame=0;frame<1800 && stage<3;++frame)
    {
        cine.Advance(.004,true,42,0,0,15,640);
        if(!cine.Active()) continue;
        auto current=cine.Pack(0,0,0);
        bool capture=stage==0 ? current.Signal.x>.59f && current.Signal.x<.65f :
                     stage==1 ? current.Signal.y>.95f : current.Signal.z>.4f && current.Signal.y<.1f;
        if(!capture) continue;
        std::memcpy(in.data,&current,sizeof(current));
        h.Dispatch({{draw,count/64}});
        std::ofstream raw("frame"+std::to_string(stage)+".bin",std::ios::binary);
        raw.write(static_cast<char*>(pixels.data),count*16);
        Require(bool(raw),"pixel readback"); ++stage;
    }
    Require(stage==3, "three real temporal phases");
    std::printf("%zu CPU-packed Vulkan channel rays passed (9 trunk + 3x3 fork segments, 10 strikes; "
                "world/eye position, leader, depth, ortho, off-frustum, HDR bounds).\n",total);
}
""")
        run(CPP,*CFLAGS,"-I"+os.environ.get("VULKAN_INCLUDE","/usr/include"),"vk.cpp","-l:libvulkan.so.1","-o","gpu")
        run(wd/"gpu")
        frames=[]
        for i in range(3):
            a=array.array("f")
            with (wd/("frame"+str(i)+".bin")).open("rb") as f: a.fromfile(f,8*160*128)
            frames.append(a)
            n=160*128
            covered=unchanged=0
            for j in range(n):
                front=a[4*(n+j)+3]>.5
                full=a[4*j:4*j+3]
                occluded=a[4*(n+j):4*(n+j)+3]
                assert all(math.isfinite(v) and 0<=v<10 for v in full)
                if front:
                    covered+=max(full)>.0001
                    assert max(occluded)==0, "visible through wall"
                else:
                    unchanged+=max(full)>.0001
                    assert full==occluded, "wall changed visible channel outside wall"
            assert covered>0 and unchanged>0, (i,covered,unchanged)
            print(f"stage {i}: {covered} lit pixels occluded; {unchanged} visible pixels unchanged")
        assert max(frames[0][2::4]) < max(frames[1][2::4]) and max(frames[2][2::4]) < max(frames[1][2::4])
        if image: save_contact(image,frames)

if __name__=="__main__": main()
