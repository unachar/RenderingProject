// c++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -Itools/test_support/field_preview_d3d12
//   tools/test_field_preview_resources_d3d12.cpp -o /tmp/test_field_preview_resources_d3d12
#include "../source/rendering/field/fieldpreviewresources.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace P = UnifiedField::FieldPreviewDrawD3D12;
namespace R = UnifiedField::FieldPreviewResourcesD3D12;
namespace
{
    unsigned checks=0;
    void Check(bool value,int line)
    {
        ++checks;
        if(!value) { std::fprintf(stderr,"field preview owner failure at %d\n",line); std::exit(1); }
    }
#define CHECK(...) Check((__VA_ARGS__),__LINE__)

    struct List final : ID3D12GraphicsCommandList
    {
        unsigned draw=0, calls=0;
        D3D12_GPU_VIRTUAL_ADDRESS cbv=0;
        D3D12_GPU_DESCRIPTOR_HANDLE srv{};
        void ResourceBarrier(UINT,const D3D12_RESOURCE_BARRIER*) override {++calls;}
        void SetPipelineState(ID3D12PipelineState*) override {++calls;}
        void SetGraphicsRootSignature(ID3D12RootSignature*) override {++calls;}
        void SetDescriptorHeaps(UINT,ID3D12DescriptorHeap* const*) override {++calls;}
        void SetGraphicsRootConstantBufferView(UINT,D3D12_GPU_VIRTUAL_ADDRESS a) override { ++calls; cbv=a; }
        void SetGraphicsRootDescriptorTable(UINT,D3D12_GPU_DESCRIPTOR_HANDLE h) override { ++calls; srv=h; }
        void RSSetViewports(UINT,const D3D12_VIEWPORT*) override {++calls;}
        void RSSetScissorRects(UINT,const D3D12_RECT*) override {++calls;}
        void OMSetRenderTargets(UINT,const D3D12_CPU_DESCRIPTOR_HANDLE*,BOOL,const D3D12_CPU_DESCRIPTOR_HANDLE*) override {++calls;}
        void IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY) override {++calls;}
        void DrawInstanced(UINT,UINT,UINT,UINT) override {++calls; ++draw;}
    };

    struct NativeShape
    {
        static constexpr UINT FrameCount=3;
        inline static ID3D12Device* active=nullptr;
        inline static ID3D12DescriptorHeap* activeHeap=nullptr;
        inline static List* list=nullptr;
        inline static UINT frameIndex=0;
        inline static UINT64 pending=1,completed=0;
        inline static bool fail=false;
        inline static unsigned initCount=0,releaseCount=0;
        inline static NativeShape* last=nullptr;

        ID3D12Device* device=nullptr;
        ID3D12DescriptorHeap* heap=nullptr;
        ID3D12RootSignature root;
        ID3D12PipelineState pso;
        D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
        ID3D12Resource camera,spheres;
        std::array<P::Constants,FrameCount> constants{};
        std::array<UnifiedField::FieldGraph::PackedNode,FrameCount> nodes{};
        std::array<unsigned,FrameCount> writes{}, referenced{};

        static ID3D12Device* CurrentDevice() noexcept { return active; }
        static ID3D12GraphicsCommandList* CurrentList() noexcept { return list; }
        static ID3D12DescriptorHeap* CurrentHeap() noexcept { return activeHeap; }
        static UINT FrameIndex() noexcept { return frameIndex; }
        static UINT64 PendingFence() noexcept { return pending; }
        static UINT64 CompletedFence() noexcept { return completed; }
        bool Init()
        {
            ++initCount;
            if(fail || !active || !activeHeap) return false;
            last=this;
            device=root.device=pso.device=camera.device=spheres.device=active;
            heap=activeHeap;
            desc.pRootSignature=&root;
            R::Detail::ApplyPipelineContract(desc);
            camera.desc={D3D12_RESOURCE_DIMENSION_BUFFER, FrameCount*P::ConstantAllocation,1,1,1,DXGI_FORMAT_UNKNOWN,
                         {1,0},D3D12_RESOURCE_FLAG_NONE};
            camera.type=D3D12_HEAP_TYPE_UPLOAD;
            camera.base=0x10000;
            spheres.desc=camera.desc;
            spheres.desc.Width=FrameCount*P::SphereStride;
            spheres.type=D3D12_HEAP_TYPE_UPLOAD;
            return true;
        }
        ~NativeShape() { ++releaseCount; if(last==this) last=nullptr; }
        ID3D12Device* Device() const noexcept { return device; }
        ID3D12DescriptorHeap* Heap() const noexcept { return heap; }
        P::PipelineBinding Pipeline() noexcept { return {&root,&pso,&desc}; }
        P::CameraBinding Camera(UINT i) noexcept { return {&camera,UINT64(i)*P::ConstantAllocation}; }
        P::SphereBinding Spheres(UINT i) noexcept { return {heap,&spheres,R::Detail::MakeSphereView(i),i,0,1}; }
        void Write(UINT i,const P::Constants& c,const UnifiedField::FieldGraph::PackedNode& n) noexcept
        {
            constants[i]=c; nodes[i]=n; ++writes[i];
        }
        void MarkReferenced(UINT i) noexcept { ++referenced[i]; }
    };

    struct Fixture
    {
        ID3D12Device device, other;
        ID3D12DescriptorHeap heap, otherHeap;
        List list, otherList;
        std::array<ID3D12Resource,P::TargetCount> color;
        ID3D12Resource depth;
        P::BorrowedFrame frame{};
        P::Constants constants{};
        R::Sphere sphere{1,2,3,4,7};
        Fixture()
        {
            NativeShape::active=&device; NativeShape::activeHeap=&heap; NativeShape::list=&list;
            NativeShape::frameIndex=0; NativeShape::pending=1; NativeShape::completed=0;
            NativeShape::fail=false; NativeShape::initCount=NativeShape::releaseCount=0;
            list.device=otherList.device=heap.device=depth.device=&device;
            heap.desc={D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,16,D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE};
            for(UINT i=0;i<P::TargetCount;++i)
            {
                color[i].device=&device;
                color[i].desc={D3D12_RESOURCE_DIMENSION_TEXTURE2D,640,360,1,1,P::TargetFormats[i],
                               {1,0},D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
                frame.targets[i]={&color[i],{SIZE_T(0x2000+i*32)},
                    {P::TargetFormats[i],D3D12_RTV_DIMENSION_TEXTURE2D,{0,0}}};
            }
            depth.desc={D3D12_RESOURCE_DIMENSION_TEXTURE2D,640,360,1,1,DXGI_FORMAT_R32_TYPELESS,
                        {1,0},D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL};
            frame.depth={&depth,{0x4000},{P::DepthFormat,D3D12_DSV_DIMENSION_TEXTURE2D,D3D12_DSV_FLAG_NONE,{0}}};
            frame.developerEnabled=true;
            frame.viewport={0,0,640,360,0,1}; frame.scissor={0,0,640,360};
            constants.emissionAndRange[3]=30;
            constants.sphereTolerance[0]=0.05f;
            constants.sphereProgram[0]=123; constants.sphereProgram[1]=999;
            constants.viewport[2]=999;
            for(const auto i:{0u,5u,10u,15u})
                constants.view[i]=constants.projection[i]=constants.inverseViewProjection[i]=1;
        }
    };

    using Owner=R::Detail::OwnerBase<NativeShape>;
}

int main()
{
    Fixture f;
    Owner owner;
    CHECK(!owner.Initialize(false));
    CHECK(NativeShape::initCount==0);
    auto disabled=f.frame; disabled.developerEnabled=false;
    CHECK(owner.Record(disabled,f.constants,f.sphere)==P::Status::Disabled && f.list.calls==0);
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    CHECK(owner.Initialize(true) && owner.Initialize(true) && NativeShape::initCount==1);
    CHECK(!owner.Initialize(false) && NativeShape::initCount==1);

    auto invalid=f.frame; invalid.scissor.left=1;
    CHECK(owner.Record(invalid,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    CHECK(NativeShape::last->writes[0]==0 && NativeShape::last->referenced[0]==0);
    invalid=f.frame; invalid.list=&f.otherList;
    CHECK(owner.Record(invalid,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    invalid=f.frame; invalid.device=&f.other;
    CHECK(owner.Record(invalid,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    auto badSphere=f.sphere; badSphere.radius=0;
    CHECK(owner.Record(f.frame,f.constants,badSphere)==P::Status::Invalid && f.list.calls==0);
    badSphere=f.sphere; badSphere.x=65537;
    CHECK(owner.Record(f.frame,f.constants,badSphere)==P::Status::Invalid && f.list.calls==0);
    auto badConstants=f.constants; badConstants.view[0]=(std::numeric_limits<float>::quiet_NaN)();
    CHECK(owner.Record(f.frame,badConstants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    // The native projection allowance certifies a bounded per-ray domain.
    // Reject partial, out-of-range and nonfinite certificates before any draw.
    for(const auto& caps : {std::array<float,2>{1,0},{0,1},{-1,1},{1,-1},{1025,1},{1,2.01f},
                           {(std::numeric_limits<float>::infinity)(),1},
                           {1,(std::numeric_limits<float>::quiet_NaN)()},
                           {(std::numeric_limits<float>::denorm_min)(),(std::numeric_limits<float>::denorm_min)()}})
    {
        badConstants=f.constants;
        badConstants.sphereTolerance[1]=caps[0];
        badConstants.sphereTolerance[2]=caps[1];
        CHECK(owner.Record(f.frame,badConstants,f.sphere)==P::Status::Invalid && f.list.calls==0);
        CHECK(NativeShape::last->writes[0]==0 && NativeShape::last->referenced[0]==0);
    }
    f.constants.sphereTolerance[1]=1024;
    f.constants.sphereTolerance[2]=2;
    f.constants.sphereTolerance[3]=999; // reserved: ignored in requests and always zero in the ABI
    NativeShape::activeHeap=&f.otherHeap;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==0);
    NativeShape::activeHeap=&f.heap;

    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Recorded);
    const auto* state=NativeShape::last;
    const auto originalNode=state->nodes[0];
    CHECK(state->constants[0].viewport[2]==640 && state->constants[0].viewport[3]==360);
    CHECK(state->constants[0].sphereProgram[0]==0 && state->constants[0].sphereProgram[1]==1);
    CHECK(state->constants[0].sphereProgram[2]==0 && state->constants[0].sphereProgram[3]==0);
    CHECK(state->constants[0].sphereTolerance[0]==0.05f && state->constants[0].sphereTolerance[1]==1024 &&
          state->constants[0].sphereTolerance[2]==2 && state->constants[0].sphereTolerance[3]==0);
    CHECK(originalNode.a==std::array<float,4>{1,2,3,4});
    CHECK(originalNode.meta==std::array<std::uint32_t,4>{0,7,0,0});
    CHECK(originalNode.b==std::array<float,4>{0,0,0,0});
    CHECK(f.list.cbv==0x10000 && f.list.srv.ptr==f.heap.start.ptr);
    CHECK(f.list.draw==1 && f.list.calls==13 && state->writes[0]==1 && state->referenced[0]==1);
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==13);
    CHECK(!owner.ShutdownAfterGpuIdle(false) && NativeShape::releaseCount==0);

    // Three frames in flight. No overwrite for a slot until that actual submission completes.
    NativeShape::frameIndex=1; NativeShape::pending=2; f.sphere.x=10;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Recorded);
    CHECK(f.list.cbv==0x10000+512 && f.list.srv.ptr==f.heap.start.ptr+32);
    CHECK(state->nodes[1].a[0]==10 && state->writes[1]==1);
    NativeShape::frameIndex=2; NativeShape::pending=3; f.sphere.x=20;
    auto referenceConstants=f.constants;
    referenceConstants.sphereTolerance[1]=referenceConstants.sphereTolerance[2]=0;
    CHECK(owner.Record(f.frame,referenceConstants,f.sphere)==P::Status::Recorded);
    CHECK(state->constants[2].sphereTolerance[1]==0 && state->constants[2].sphereTolerance[2]==0);
    CHECK(f.list.cbv==0x10000+1024 && f.list.srv.ptr==f.heap.start.ptr+64);
    CHECK(state->nodes[2].a[0]==20 && state->writes[2]==1);
    NativeShape::frameIndex=0; NativeShape::pending=4; f.sphere.x=30;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid);
    CHECK(f.list.calls==39 && std::memcmp(&state->nodes[0],&originalNode,sizeof(originalNode))==0);
    NativeShape::completed=1;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Recorded);
    CHECK(state->nodes[0].a[0]==30 && state->writes[0]==2 && state->referenced[0]==2);
    CHECK(state->nodes[1].a[0]==10 && state->nodes[2].a[0]==20 && NativeShape::initCount==1);

    NativeShape::pending=5; NativeShape::frameIndex=3;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    NativeShape::frameIndex=1;
    NativeShape::completed=5;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    NativeShape::completed=4; NativeShape::pending=(std::numeric_limits<UINT64>::max)();
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    NativeShape::pending=0;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    CHECK(owner.ShutdownAfterGpuIdle(true) && NativeShape::releaseCount==1);
    CHECK(owner.ShutdownAfterGpuIdle(false) && NativeShape::releaseCount==1);

    NativeShape::pending=6;
    NativeShape::fail=true;
    CHECK(!owner.Initialize(true) && !owner.Initialize(true) && NativeShape::initCount==2);
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    CHECK(owner.ShutdownAfterGpuIdle(false));
    NativeShape::fail=false;
    CHECK(owner.Initialize(true) && NativeShape::initCount==3);
    f.device.health=-1;
    CHECK(owner.Record(f.frame,f.constants,f.sphere)==P::Status::Invalid && f.list.calls==52);
    CHECK(owner.ShutdownAfterGpuIdle(false) && NativeShape::releaseCount==3);
    std::printf("field preview resources: %u native-shaped lifecycle/recording checks PASS\n",checks);
}
