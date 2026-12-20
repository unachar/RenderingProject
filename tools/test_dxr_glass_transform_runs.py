"""Check the actual DXR metadata fill against the original per-entry DirectXMath path.

python3 tools/test_dxr_glass_transform_runs.py --directxmath PATH/Inc --sal PATH
Supply a GCC/Clang toolchain, DirectXMath's headers and a directory providing sal.h.
--baseline-ref can compare the complete metadata fill against a pinned previous revision.
--bench also times CPU buffer fills, not D3D12 execution or game frame time.
"""
import argparse
import os
from pathlib import Path
import shlex
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SRC = (ROOT / 'source/rendering/raytracing.cpp').read_text(encoding='utf-8-sig')
STRUCT = SRC[SRC.index('    struct GlassMesh'):SRC.index('    struct GlassDescriptorRecord')]
body = SRC.split('        frame.GlassDescriptors.resize(count);', 1)[1].split('            meshes[i] = m;', 1)[0]
fill = body[body.index('            UINT indexBitWidth = 0;'):] + '            meshes[i] = m;\n        }\n'
legacy = """
        for (UINT i = 0; i < count; ++i)
        {
            const auto& g = frame.SceneGeometry[i];
            GlassMesh m{};
            const XMMATRIX world = XMLoadFloat4x4(&g.World);
            XMStoreFloat4x4(&m.World, XMMatrixTranspose(world));
            XMStoreFloat4x4(&m.NormalToWorld, XMMatrixInverse(nullptr, world));
"""
prefix = r"""
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>
#include <DirectXMath.h>
using namespace DirectX;
using UINT = uint32_t;
namespace ProcStudio { using TextureGpuParams = std::array<uint32_t,52>; }
struct ID3D12Resource { uint64_t address; uint64_t GetGPUVirtualAddress() const { return address; } };
template<class T> using ComPtr=T*;
constexpr UINT DXGI_FORMAT_R16_UINT=57;
struct Geometry {
    uint64_t SurfaceOwner{};
    XMFLOAT4X4 World{};
    ID3D12Resource *Vertices{}, *Indices{}, *Texture{}, *ShadowTexture{};
    struct { uint64_t BufferLocation; UINT StrideInBytes, SizeInBytes; } VertexView{};
    struct { uint64_t BufferLocation; UINT Format; } IndexView{};
    UINT IndexCount{}, TextureResidentMip{}, MediumID{}, ShadowMode{}, EmissionRevision{};
    bool TwoSidedShadow{}, UsesAssetMaterial{};
    XMFLOAT4 BaseColor{}, Emission{}, BakedEmission{};
    XMFLOAT3 Absorption{};
    float IOR{}, Transmission{}, Roughness{}, Metallic{}, Thickness{}, TransmissionRoughness{}, Fresnel{}, ShadowCutoff{};
    ProcStudio::TextureGpuParams Noise[1]{};
};
using RaytracingGeometry = Geometry;
struct Frame { std::vector<Geometry> SceneGeometry; };
static unsigned inverseCalls;
#ifdef COUNT
static XMMATRIX XM_CALLCONV countedInverse(XMVECTOR* d, FXMMATRIX m) {
    ++inverseCalls; return XMMatrixInverse(d,m);
}
#define XMMatrixInverse countedInverse
#endif
"""
def func(name, head, tail=fill):
    return ('__attribute__((noinline)) static void '+name+'(const Frame& frame, GlassMesh* meshes) {\n'
            'const UINT count = UINT(frame.SceneGeometry.size());\n'+head+tail+'}\n')
suffix = r"""
static ID3D12Resource resources[] = {{0x1000},{0x4000},{0x8000}};
static Geometry make(unsigned i,unsigned group,unsigned key,bool edge) {
    Geometry g{}; float f=float(key%809);
    XMStoreFloat4x4(&g.World, XMMatrixScaling(1.f+f/270,1.f+f/300,1.f+f/100)*
        XMMatrixRotationY(f*.03f)*XMMatrixTranslation(f*.5f,3.f,1.f+f));
    if (edge) {
        g.World=XMFLOAT4X4(1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1);
        auto bit=[](uint32_t v){return std::bit_cast<float>(v);};
        switch(key%8){
        case 0: break; case 1: g.World._21=bit(0x80000000u);break;
        case 2: g.World._44=0.f;break; case 3:g.World._44=bit(0x7f800000u);break;
        case 4:g.World._21=bit(0x7fc00001u);break; case 5:g.World._21=bit(0x7fc00002u);break;
        case 6:g.World._23=bit(0x7f800003u);break; default:g.World._12=bit(1);break;
        }
    }
    g.SurfaceOwner=(uint64_t(group)<<32u)|(i+1u);g.Vertices=&resources[i%3];
    g.Indices=i%3?&resources[(i+1)%3]:nullptr;g.Texture=i%5?&resources[1]:nullptr;
    g.ShadowTexture=i%4?nullptr:&resources[2];g.VertexView={g.Vertices->address+i,12u+i%30,65536u};
    g.IndexView={g.Indices?g.Indices->address+i*3u:0u,i%2?DXGI_FORMAT_R16_UINT:42u};
    g.EmissionRevision=i%2;g.ShadowMode=i%4;g.TwoSidedShadow=(i/4)%2;g.UsesAssetMaterial=i%3;
    g.TextureResidentMip=i%6;g.MediumID=i+2;g.IndexCount=i+3;
    float v=float(i);g.BaseColor={v,.5f,1.f,1.f};g.Emission={0,v,1,1};g.BakedEmission={1,0,v,1};
    g.Absorption={1,v,0};g.IOR=1+v;g.Transmission=v/100;g.Roughness=v/250;g.Metallic=v/20;
    g.Thickness=v+3;g.TransmissionRoughness=v/230;g.Fresnel=v/260;g.ShadowCutoff=v/300;
    for(unsigned j=0;j<g.Noise[0].size();++j)g.Noise[0][j]=i*79+j;
    return g;
}
using Fill=void (*)(const Frame&,GlassMesh*);
static double timed(Fill f,const Frame& frame,std::vector<GlassMesh>& out){
    auto start=std::chrono::steady_clock::now();
    for(int t=0;t<75;++t){
        f(frame,out.data());
        asm volatile(""::"g"(out.data()):"memory");
    }
    return std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-start).count()/75;
}
int main(){
    unsigned cases=0, rows=0;
    for(unsigned mode=0;mode<6;++mode) for(unsigned n: {0u,1u,2u,31u,4096u}){
        Frame frame; unsigned runs=0;
        for(unsigned i=0;i<n;++i){
            unsigned group=mode==0?i:mode==1?i/4:mode==2?0:mode==3?i/7:mode==4?i/4:i;
            unsigned key=mode==0?i:mode==1?i/4:mode==2?0:mode==3?i/3:mode==4?i/2:0;
            auto g=make(i,group,key,mode==4);
            if(!i || std::memcmp(&g.World,&frame.SceneGeometry.back().World,sizeof(g.World))!=0 ||
                (g.SurfaceOwner>>32)!=(frame.SceneGeometry.back().SurfaceOwner>>32))++runs;
            frame.SceneGeometry.push_back(g);
        }
        std::vector<GlassMesh> a(n),b(n);
        inverseCalls=0;baseline(frame,a.data()); unsigned old=inverseCalls;
        inverseCalls=0;production(frame,b.data()); unsigned now=inverseCalls;
        if(n && std::memcmp(a.data(),b.data(),n*sizeof(GlassMesh))){std::fprintf(stderr,"byte mismatch mode %u n %u\n",mode,n);return 1;}
#ifdef COUNT
        if(old!=n || now!=runs){std::fprintf(stderr,"inverse calls mode %u n %u old=%u new=%u expected=%u\n",mode,n,old,now,runs);return 2;}
        if(n==4096)std::printf("mode %u: %u -> %u inverses\n",mode,old,now);
#else
        if(n==4096 && mode<4){
            std::vector<double> times[2];
            for(int k=0;k<14;++k){int j=k%2;
                times[j].push_back(timed(j?production:baseline,frame,b));
                times[1-j].push_back(timed(j?baseline:production,frame,b));}
            for(auto& v:times)std::sort(v.begin(),v.end());
            std::printf("mode %u: median %.1f -> %.1f us\n",mode,times[0][7],times[1][7]);}
#endif
        ++cases;rows+=n;
    }
    std::printf("%u cases / %u metadata rows bit-identical\n",cases,rows);
}
"""
p = argparse.ArgumentParser()
p.add_argument('--directxmath', required=True)
p.add_argument('--sal', required=True)
p.add_argument('--bench', action='store_true')
p.add_argument('--baseline-ref')
args = p.parse_args()
baseline_fill = func('baseline', legacy)
if args.baseline_ref:
    old = subprocess.check_output(['git','show',args.baseline_ref+':source/rendering/raytracing.cpp'], cwd=ROOT).decode('utf-8-sig')
    old_loop = old.split('        frame.GlassDescriptors.resize(count);', 1)[1].split('            meshes[i] = m;', 1)[0]
    baseline_fill = func('baseline',old_loop,'            meshes[i] = m;\n        }\n')
with tempfile.TemporaryDirectory() as d:
    test = Path(d)/'test.cpp'
    test.write_text(prefix+STRUCT+baseline_fill+func('production',body[:body.index('            UINT indexBitWidth = 0;')])+suffix)
    for flags in ([['-DCOUNT'],[]] if args.bench else [['-DCOUNT']]):
        subprocess.run(shlex.split(os.environ.get('CXX','c++'))+['-std=c++20','-O2','-I'+args.directxmath,
                       '-I'+args.sal,*flags,str(test),'-o',str(Path(d)/'test')],check=True)
        subprocess.run([str(Path(d)/'test')],check=True)
