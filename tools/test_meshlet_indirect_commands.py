"""Exercise the production indirect culling declaration, callbacks and live RenderGraph transitions (no GPU)."""
import os
from pathlib import Path
import subprocess
import tempfile

from test_rendergraph_replay import MOCK, SOURCE

CPP = r'''
#include <array>
#include <cstdio>
#include "rendergraph.cpp"
constexpr UINT D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE=64, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT=4;
struct D3D12_DISPATCH_ARGUMENTS { UINT x,y,z; };
#include "constants.inc"
struct Handle { UINT id; UINT Get()const{return id;} explicit operator bool()const{return id!=0;} };
struct State {
    struct { UINT Capacity; } Parameters;
    Handle CullArgsPSO, CullSignature, CullPSO, DispatchPSO;
} s;
State& Data(){return s;}
struct Buffer { ID3D12Resource r{9}; ID3D12Resource* Resource(){return &r;} };
struct {Buffer Arguments;} frame;
auto& Current(){return frame;}
void BindCompute(ID3D12GraphicsCommandList* p, bool indirect=false){p->Mark(indirect?91:90);}
namespace RenderProfiler {struct ScopedEvent{ScopedEvent(const char*,ID3D12GraphicsCommandList*){}};}
namespace VirtualGeometryMeshNodes {
enum class Variant {MeshletOpaque,MeshletVelocity};
bool ready[2]{};bool Ready(Variant i){return ready[(UINT)i];} constexpr UINT MaxClusters=1500000;
}
namespace OcclusionCulling { bool valid=false;bool GetPreviousResource(){return valid;}UINT ReadState(){return 64;} }
void run(UINT cap,bool hasGen,bool hasSig,bool opaque,bool velocity,UINT prior,bool hizOn) {
    s={{cap},{hasGen?3u:0u},{hasSig?4u:0u},{5u},{6u}};
    VirtualGeometryMeshNodes::ready[0]=opaque;VirtualGeometryMeshNodes::ready[1]=velocity;
    OcclusionCulling::valid=hizOn;
    RenderGraph graph;std::array<ID3D12Resource,8> resources;std::array<RenderGraph::ResourceHandle,8> handles;
    for(UINT i=0;i<8;++i){resources[i].id=i;handles[i]=graph.ImportResource({"other",&resources[i],64,64,true,true});}
    auto [instances,materials,asset1,hiz,candidate,stats,visible,unused]=handles;(void)unused;
    std::array<RenderGraph::ResourceHandle,1> asset{asset1};
    auto args=graph.ImportResource({"args",Current().Arguments.Resource(),prior,4,true,true});
    graph.AddPass("prior cluster", [=](auto& b){b.Write(stats,8).Write(candidate,8);}, [](auto*p){p->Mark(80);});
#include "passes.inc"
    assert(graph.Compile()); ID3D12GraphicsCommandList list;
    assert(graph.Execute(&list));
    UINT state=prior,statsUav=0,candidateUav=0,pso=0;
    bool use=cap>=CullIndirectMinCapacity && hasSig&&hasGen;
    bool mesh=!(opaque&&velocity&&cap<=VirtualGeometryMeshNodes::MaxClusters);
    std::vector<UINT> calls;
    for(auto x:list.trace) {
        if(x.kind==1&&x.id==9){assert(state==x.before);state=x.after;}
        if(x.kind==2&&x.id==5)++statsUav;
        if(x.kind==2&&x.id==4)++candidateUav;
        if(x.kind==4){calls.push_back(x.id);}
        if(x.kind==5){pso=x.id;}
        if(x.kind==6){assert(pso==3||pso==5||pso==6);calls.push_back(100+pso);
            if(pso==3||pso==6){assert(state==8&&x.id==1);}else assert(x.id==(cap+63)/64);
        }
        if(x.kind==7){assert(pso==5&&x.id==4&&x.before==9&&x.after==12&&state==4);calls.push_back(205);}
    }
    std::vector<UINT>want{80};if(use){want.push_back(90);want.push_back(103);}
    want.push_back(use?91:90);want.push_back(use?205:105);
    if(mesh){want.push_back(90);want.push_back(106);}
    assert(calls==want&&state==4&&candidateUav>=1&&statsUav>=1);
}
int main(){unsigned n=0;for(UINT cap:{1u,64u,131071u,131072u,1500000u,2000000u,4000000u})
for(UINT m=0;m<32;++m)for(UINT init:{0u,4u,8u}){run(cap,m&1,m&2,m&4,m&8,init,m&16);++n;}
std::printf("%u production RenderGraph/recorder cases, direct/indirect, optional PSO and mesh-node/fallback paths verified.\n",n);}
'''

def main():
    src=(SOURCE/'meshshader/meshshaderrenderer.cpp').read_text()
    c=src[src.index('        constexpr uint32_t CullIndirectMinCapacity'):src.index('\n',src.index('static_assert(CullIndirectOffset'))]
    a=src.index('        const bool indirectCull = s.Parameters.Capacity');b=src.index('        s.Active = true;',a)
    assert 'indirectCull ? &f.Candidates : &f.Arguments' in src
    assert 'prepare(f.Arguments, 2, 12);' in src
    assert 'cullArg.Type = D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH;' in src
    assert 'state.CullSignature.Reset();' in src and 'state.CullArgsPSO.Reset();' in src
    mock=MOCK.replace('    void Mark(UINT i)', '''
    void SetPipelineState(UINT p){trace.push_back({5,p});}
    void Dispatch(UINT x,UINT y,UINT z){assert(y==1&&z==1);trace.push_back({6,x});}
    void ExecuteIndirect(UINT sig,UINT count,ID3D12Resource* b,UINT offset,void* countBuf,UINT co){
        assert(count==1&&!countBuf&&co==0);trace.push_back({7,sig,b->id,offset});}
    void Mark(UINT i)''')
    with tempfile.TemporaryDirectory(prefix='meshlet-indirect-record-') as td:
        d=Path(td)
        for f in ['rendergraph.cpp','rendergraph.h']:(d/f).write_text((SOURCE/f).read_text(encoding='utf-8-sig'))
        (d/'pch.h').write_text(mock)
        for f in ['d3d12.h','transientarena.h']:(d/f).write_text('#include "pch.h"\n')
        (d/'constants.inc').write_text(c);(d/'passes.inc').write_text(src[a:b],encoding='utf8');(d/'test.cpp').write_text(CPP)
        cmd=(['cl','/nologo','/std:c++20','/EHsc','/O2','/utf-8','/I.','test.cpp'] if os.name=='nt' else
             [os.getenv('CXX','c++'),'-std=c++20','-O2','-I.','test.cpp','-o','test.exe'])
        subprocess.run(cmd,cwd=d,check=True);subprocess.run([d/'test.exe'],cwd=d,check=True)
if __name__=='__main__':main()
