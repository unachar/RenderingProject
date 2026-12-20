// Compile against the CPU command recorder:
// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Itools/test_support/field_preview_d3d12
//   tools/test_field_preview_draw_d3d12.cpp -o /tmp/test_field_preview_draw_d3d12
#include "../source/rendering/field/fieldpreviewdrawd3d12.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>

namespace P=UnifiedField::FieldPreviewDrawD3D12;
namespace
{
unsigned checks=0;
void Check(bool valid,int line)
{
    ++checks;
    if(!valid) {std::fprintf(stderr,"field_preview_draw_d3d12 failure at %d\n",line); std::exit(1);}
}
#define CHECK(x) Check((x),__LINE__)

enum Event {Barrier, Pso, Root, Heap, Cbv, Srv, Viewport, Scissor, OmOn, Topology, Draw, OmOff};

struct List:ID3D12GraphicsCommandList
{
    std::vector<Event> events;
    std::array<D3D12_RESOURCE_BARRIER,7> begin{},end{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE,6> rtv{};
    D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
    D3D12_GPU_DESCRIPTOR_HANDLE srv{};
    D3D12_GPU_VIRTUAL_ADDRESS camera=0;
    D3D12_VIEWPORT vp{};
    D3D12_RECT sc{};
    ID3D12PipelineState* pso=nullptr;
    ID3D12RootSignature* root=nullptr;
    ID3D12DescriptorHeap* heap=nullptr;
    bool bound=false;
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b) override
    {
        CHECK(n==7 && b && !bound);
        std::copy_n(b,n,events.empty()?begin.begin():end.begin());
        events.push_back(Barrier);
    }
    void SetPipelineState(ID3D12PipelineState* p) override {pso=p;events.push_back(Pso);}
    void SetGraphicsRootSignature(ID3D12RootSignature* r) override {root=r;events.push_back(Root);}
    void SetDescriptorHeaps(UINT n,ID3D12DescriptorHeap* const* h) override
    {CHECK(n==1 && h);heap=h[0];events.push_back(Heap);}
    void SetGraphicsRootConstantBufferView(UINT n,D3D12_GPU_VIRTUAL_ADDRESS a) override
    {CHECK(n==P::ConstantsRoot);camera=a;events.push_back(Cbv);}
    void SetGraphicsRootDescriptorTable(UINT n,D3D12_GPU_DESCRIPTOR_HANDLE h) override
    {CHECK(n==P::SphereTableRoot);srv=h;events.push_back(Srv);}
    void RSSetViewports(UINT n,const D3D12_VIEWPORT* v) override
    {CHECK(n==1 && v);vp=*v;events.push_back(Viewport);}
    void RSSetScissorRects(UINT n,const D3D12_RECT* r) override
    {CHECK(n==1 && r);sc=*r;events.push_back(Scissor);}
    void OMSetRenderTargets(UINT n,const D3D12_CPU_DESCRIPTOR_HANDLE* targets,BOOL range,
                            const D3D12_CPU_DESCRIPTOR_HANDLE* depth) override
    {
        CHECK(!range);
        if(n) {
            CHECK(n==6 && targets && depth && !bound);
            std::copy_n(targets,6,rtv.begin());dsv=*depth;bound=true;events.push_back(OmOn);
        } else {
            CHECK(!targets && !depth && bound);
            bound=false;events.push_back(OmOff);
        }
    }
    void IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY value) override
    {CHECK(value==D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);events.push_back(Topology);}
    void DrawInstanced(UINT vertices,UINT instances,UINT first,UINT instance) override
    {CHECK(vertices==3 && instances==1 && first==0 && instance==0 && bound);events.push_back(Draw);}
};

struct Fixture
{
    ID3D12Device device;
    ID3D12Device foreign;
    List list;
    ID3D12DescriptorHeap heap;
    ID3D12RootSignature root;
    ID3D12PipelineState state;
    std::array<ID3D12Resource,6> color;
    ID3D12Resource depth, cb, nodes;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso{};
    P::BorrowedFrame frame{};

    explicit Fixture(UINT width=1280,UINT height=720)
    {
        for(ID3D12DeviceChild* child:std::array<ID3D12DeviceChild*,7>{&list,&heap,&root,&state,&depth,&cb,&nodes})
            child->device=&device;
        pso.pRootSignature=&root;
        pso.RasterizerState={D3D12_FILL_MODE_SOLID,D3D12_CULL_MODE_NONE,1};
        pso.DepthStencilState={1,D3D12_DEPTH_WRITE_MASK_ALL,D3D12_COMPARISON_FUNC_GREATER,0};
        pso.SampleMask=~0u; pso.NumRenderTargets=6; pso.DSVFormat=P::DepthFormat;
        pso.SampleDesc={1,0}; pso.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
        pso.BlendState.RenderTarget[0].RenderTargetWriteMask=D3D12_COLOR_WRITE_ENABLE_ALL;
        frame.developerEnabled=true; frame.device=&device; frame.list=&list;
        frame.pipeline={&root,&state,&pso};
        for(unsigned i=0;i<6;++i) {
            color[i].device=&device;
            color[i].desc={D3D12_RESOURCE_DIMENSION_TEXTURE2D,width,height,1,1,P::TargetFormats[i],{1,0},
                           D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
            frame.targets[i]={&color[i],{0x2000+SIZE_T(i)*32},{P::TargetFormats[i],D3D12_RTV_DIMENSION_TEXTURE2D,{0,0}}};
            pso.RTVFormats[i]=P::TargetFormats[i];
        }
        depth.desc={D3D12_RESOURCE_DIMENSION_TEXTURE2D,width,height,1,1,DXGI_FORMAT_R32_TYPELESS,{1,0},
                    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
        frame.depth={&depth,{0x4000},{P::DepthFormat,D3D12_DSV_DIMENSION_TEXTURE2D,D3D12_DSV_FLAG_NONE,{0}}};
        frame.viewport={0,0,float(width),float(height),0,1};
        frame.scissor={0,0,LONG(width),LONG(height)};
        cb.desc={D3D12_RESOURCE_DIMENSION_BUFFER,1024,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},D3D12_RESOURCE_FLAG_NONE};
        cb.type=D3D12_HEAP_TYPE_UPLOAD;
        cb.base=0x10000;
        frame.camera={&cb,256};
        nodes.desc={D3D12_RESOURCE_DIMENSION_BUFFER,10*P::SphereStride,1,1,1,DXGI_FORMAT_UNKNOWN,{1,0},D3D12_RESOURCE_FLAG_NONE};
        heap.desc={D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,16,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
        frame.spheres={&heap,&nodes,{DXGI_FORMAT_UNKNOWN,D3D12_SRV_DIMENSION_BUFFER,
            D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,{1,4,P::SphereStride,D3D12_BUFFER_SRV_FLAG_NONE}},7,3,1};
    }

    void Verify()
    {
        CHECK(P::TryRecord(frame)==P::Status::Recorded);
        const std::vector<Event> expected{Barrier,Pso,Root,Heap,Cbv,Srv,Viewport,Scissor,OmOn,Topology,Draw,OmOff,Barrier};
        CHECK(list.events==expected && !list.bound);
        CHECK(list.heap==&heap && list.root==&root && list.pso==&state);
        CHECK(list.camera==cb.base+frame.camera.byteOffset);
        CHECK(list.srv.ptr==heap.start.ptr+frame.spheres.slot*device.increment);
        CHECK(list.vp.Width==frame.viewport.Width && list.vp.Height==frame.viewport.Height &&
              list.sc.right==frame.scissor.right && list.sc.bottom==frame.scissor.bottom);
        CHECK(list.dsv.ptr==frame.depth.handle.ptr);
        for(unsigned i=0;i<7;++i) {
            const bool z=i==6;
            const auto expectedAfter=z?D3D12_RESOURCE_STATE_DEPTH_WRITE:D3D12_RESOURCE_STATE_RENDER_TARGET;
            const auto* resource=z?frame.depth.resource:frame.targets[i].resource;
            CHECK(list.begin[i].Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION &&
                  list.begin[i].Transition.pResource==resource && list.end[i].Transition.pResource==resource);
            CHECK(list.begin[i].Transition.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES &&
                  list.end[i].Transition.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
            CHECK(list.begin[i].Transition.StateBefore==D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE &&
                  list.begin[i].Transition.StateAfter==expectedAfter &&
                  list.end[i].Transition.StateBefore==expectedAfter &&
                  list.end[i].Transition.StateAfter==D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            if(!z) CHECK(list.rtv[i].ptr==frame.targets[i].handle.ptr);
        }
    }
};

template<class Change> void Reject(Change change)
{
    Fixture test;
    change(test);
    CHECK(P::TryRecord(test.frame)==P::Status::Invalid && test.list.events.empty());
}
}

int main()
{
    CHECK(P::TryRecord({})==P::Status::Disabled);
    Fixture full; full.Verify();
    Fixture internal(672,384); internal.Verify();
    Fixture inactive;
    inactive.frame.developerEnabled=false;
    CHECK(P::TryRecord(inactive.frame)==P::Status::Disabled && inactive.list.events.empty());

    Reject([](Fixture& f){f.frame.list=nullptr;});
    Reject([](Fixture& f){f.list.type=D3D12_COMMAND_LIST_TYPE_COMPUTE;});
    Reject([](Fixture& f){f.device.health=-1;});
    Reject([](Fixture& f){f.depth.device=&f.foreign;});
    Reject([](Fixture& f){f.state.device=&f.foreign;});
    Reject([](Fixture& f){f.heap.device=&f.foreign;});
    Reject([](Fixture& f){f.pso.DepthStencilState.DepthFunc=D3D12_COMPARISON_FUNC_GREATER_EQUAL;});
    Reject([](Fixture& f){f.pso.DepthStencilState.DepthWriteMask=D3D12_DEPTH_WRITE_MASK_ZERO;});
    Reject([](Fixture& f){f.pso.PrimitiveTopologyType=D3D12_PRIMITIVE_TOPOLOGY_TYPE_LINE;});
    Reject([](Fixture& f){f.pso.InputLayout.NumElements=1;});
    Reject([](Fixture& f){f.pso.RasterizerState.DepthClipEnable=0;});
    Reject([](Fixture& f){f.pso.BlendState.RenderTarget[0].BlendEnable=1;});
    Reject([](Fixture& f){f.pso.BlendState.IndependentBlendEnable=1;});
    Reject([](Fixture& f){f.pso.RTVFormats[2]=DXGI_FORMAT_R16G16B16A16_FLOAT;});
    Reject([](Fixture& f){f.pso.SampleDesc.Count=2;});
    Reject([](Fixture& f){f.frame.targets[1]=f.frame.targets[5];});
    Reject([](Fixture& f){f.frame.targets[1].handle=f.frame.targets[5].handle;});
    Reject([](Fixture& f){f.frame.targets[2].resource=&f.depth;});
    Reject([](Fixture& f){f.frame.spheres.resource=&f.color[0];});
    Reject([](Fixture& f){f.frame.spheres.resource=&f.cb;});
    Reject([](Fixture& f){f.frame.depth.view.Flags=D3D12_DSV_FLAG_READ_ONLY_DEPTH;});
    Reject([](Fixture& f){f.frame.targets[2].view.Texture2D.MipSlice=1;});
    Reject([](Fixture& f){f.depth.desc.Width/=2;});
    Reject([](Fixture& f){f.depth.desc.Format=DXGI_FORMAT_R32_FLOAT;});
    Reject([](Fixture& f){f.color[1].desc.MipLevels=2;});
    Reject([](Fixture& f){f.color[0].desc.DepthOrArraySize=2;});
    Reject([](Fixture& f){f.frame.viewport.TopLeftX=1;});
    Reject([](Fixture& f){f.frame.viewport.Width=std::numeric_limits<float>::quiet_NaN();});
    Reject([](Fixture& f){f.frame.viewport.MaxDepth=.9f;});
    Reject([](Fixture& f){f.frame.scissor.right-=1;});
    Reject([](Fixture& f){f.frame.camera.byteOffset=7;});
    Reject([](Fixture& f){f.frame.camera.byteOffset=768;});
    Reject([](Fixture& f){f.cb.type=D3D12_HEAP_TYPE_DEFAULT;});
    Reject([](Fixture& f){f.cb.base=0;});
    Reject([](Fixture& f){f.frame.spheres.slot=f.heap.desc.NumDescriptors;});
    Reject([](Fixture& f){f.heap.desc.Type=D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER;});
    Reject([](Fixture& f){f.heap.desc.Flags=D3D12_DESCRIPTOR_HEAP_FLAG_NONE;});
    Reject([](Fixture& f){f.heap.start.ptr=(std::numeric_limits<UINT64>::max)()-32;});
    Reject([](Fixture& f){f.frame.spheres.view.Buffer.StructureByteStride=16;});
    Reject([](Fixture& f){f.frame.spheres.view.Buffer.NumElements=50;});
    Reject([](Fixture& f){f.frame.spheres.view.Buffer.FirstElement=(std::numeric_limits<UINT64>::max)();});
    Reject([](Fixture& f){f.frame.spheres.programFirst=4;});
    Reject([](Fixture& f){f.frame.spheres.programCount=2;});
    Reject([](Fixture& f){f.frame.spheres.view.Buffer.Flags=D3D12_BUFFER_SRV_FLAG_RAW;});
    Reject([](Fixture& f){f.nodes.desc.Flags=D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE;});
    std::printf("field_preview_draw_d3d12: %u command-recording and validation checks passed\n",checks);
}
