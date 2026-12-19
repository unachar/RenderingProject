// c++ -std=c++20 -pthread -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_bake_service.cpp -o /tmp/test_field_mesh_bake_service
#include "rendering/field/fieldmeshbakeservice.h"
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <future>
#include <iostream>
#include <memory>
#include <type_traits>
#include <set>
#include <vector>

namespace F = UnifiedField::FieldMeshBake;
namespace B = UnifiedField::FieldMeshBudget;
namespace S = UnifiedField::FieldMeshGpuStorage;
namespace A = UnifiedField::FieldMeshGpuAsync;
namespace P = UnifiedField::FieldMeshGpuPipeline;
namespace FS = FieldSurface;
unsigned checks=0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)
struct Res;
struct MockState { std::set<Res*> objects; unsigned read=0, packed=0, writes=0, leases=0, allocs=0; };
struct Res : ID3D12Resource {
    MockState& stats;
    D3D12_RESOURCE_STATES state=D3D12_RESOURCE_STATE_COMMON;
    Res(MockState& s,ID3D12Device* d,S::BufferSpec spec):stats(s) {
        device=d; type=spec.heap; desc.Width=spec.bytes; desc.Flags=spec.flags;
        if (type==D3D12_HEAP_TYPE_UPLOAD) state=D3D12_RESOURCE_STATE_GENERIC_READ;
        if (type==D3D12_HEAP_TYPE_READBACK) state=D3D12_RESOURCE_STATE_COPY_DEST;
        stats.objects.insert(this);
    }
    ~Res(){stats.objects.erase(this);}
};
struct Lease { D3D12_GPU_DESCRIPTOR_HANDLE gpu; };
struct Backend {
    using Buffer=std::unique_ptr<Res>;
    using Descriptor=std::unique_ptr<Lease>;
    MockState stats;
    ID3D12Device device;
    ID3D12DescriptorHeap heap;
    B::ScanStatusRecord scan{0,1,8,1,1};
    B::ValidationStatus reserved{0,1};
    B::CompactionStatusRecord compact{0,1,1,2};
    bool failReads=false;
    std::vector<float> samples;
    Backend(){heap.device=&device;heap.desc.NumDescriptors=128;}
    bool Healthy()const {return device.health>=0;}
    ID3D12Device* Device(){return &device;}
    ID3D12DescriptorHeap* Heap(){return &heap;}
    unsigned DescriptorCapacity()const{return 64;}
    S::MemoryWindow Memory()const{return {1000000,true};}
    S::AllocationInfo Query(S::BufferSpec s)const{return {(s.bytes+63)/64*64,64};}
    Buffer MakeBuffer(S::BufferSpec s){++stats.allocs;return std::make_unique<Res>(stats,&device,s);}
    Descriptor MakeView(S::ViewSpec,const Buffer& b){
        CHECK(b); return std::make_unique<Lease>(Lease{{heap.start.ptr+32*++stats.leases}});
    }
    static auto Get(const Buffer& b){return b.get();}
    static auto Gpu(const Descriptor& d){return d->gpu;}
    static void MarkReferenced(Descriptor& d){CHECK(d);}
    bool Write(const Buffer& b,const void* p,std::size_t bytes){
        CHECK(p && b && b->desc.Width==bytes);++stats.writes;
        if (bytes==sizeof(float)*8) samples.assign(static_cast<const float*>(p),static_cast<const float*>(p)+8);
        return true;
    }
    bool Read(const Buffer& b,void* p,std::size_t bytes){
        CHECK(b && b->desc.Width==bytes);++stats.read;
        if (failReads) return false;
        if (bytes==20) std::memcpy(p,&scan,bytes);
        else if (bytes==8) std::memcpy(p,&reserved,bytes);
        else if (bytes==16) std::memcpy(p,&compact,bytes);
        else CHECK(false);
        return true;
    }
    template<class Fn> static bool WithPacked(const Buffer& b,std::size_t bytes,Fn callback) {
        CHECK(b && b->desc.Width==bytes && bytes==96);++b->stats.packed;
        const std::array<B::TriangleRecord,2> quads{{
            {{0,0,0.5f,1},{1,0,0.5f,1},{0,1,0.5f,1}},
            {{1,0,0.5f,1},{1,1,0.5f,1},{0,1,0.5f,1}}}};
        callback(quads.data());
        return true;
    }
    void Decay(){for (auto* r:stats.objects) if (r->type==D3D12_HEAP_TYPE_DEFAULT) r->state=D3D12_RESOURCE_STATE_COMMON;}
};
struct List final:ID3D12GraphicsCommandList {
    unsigned dispatches=0, methods=0;
    explicit List(Backend& b){device=&b.device;}
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b)override{
        ++methods;
        for (UINT i=0;i<n;++i) {
            if (b[i].Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                auto* r=static_cast<Res*>(b[i].Transition.pResource);
                CHECK(r->state==b[i].Transition.StateBefore);
                r->state=b[i].Transition.StateAfter;
            } else CHECK(static_cast<Res*>(b[i].UAV.pResource)->state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        }
    }
    void CopyBufferRegion(ID3D12Resource* d,UINT64 x,ID3D12Resource* s,UINT64 y,UINT64 n)override{
        ++methods;CHECK(!x && !y && n && n<=d->GetDesc().Width && n<=s->GetDesc().Width);
    }
    void SetComputeRootSignature(ID3D12RootSignature*)override{++methods;}
    void SetPipelineState(ID3D12PipelineState*)override{++methods;}
    void SetComputeRoot32BitConstants(UINT,UINT,const void*,UINT)override{++methods;}
    void SetComputeRootDescriptorTable(UINT,D3D12_GPU_DESCRIPTOR_HANDLE)override{++methods;}
    void Dispatch(UINT x,UINT y,UINT z)override{CHECK(x && y==1 && z==1);++dispatches;}
};
ID3D12Device* cacheDevice=nullptr;
bool enabled=true;
ID3D12RootSignature root{};
ID3D12PipelineState mockPso{};
struct P::Cache::State {};
P::Cache::Cache() noexcept=default;
P::Cache::~Cache()=default;
P::NativePass P::Cache::Get(ID3D12Device* d,Pass)const noexcept{
    return enabled && cacheDevice==d ? NativePass{&root,&mockPso} : NativePass{};
}
using Service=F::Service<Backend>;
static_assert(std::is_nothrow_move_constructible_v<Service::Task> &&
              !std::is_move_assignable_v<Service::Task>);
static_assert(std::is_nothrow_move_constructible_v<Service::Completion> &&
              !std::is_move_assignable_v<Service::Completion>);
F::BakeRequest Plane(std::uint64_t rev)
{
    return {rev,{{0,0,0},{1,1,1},1,1,1},std::make_shared<const F::Evaluator>(
        [](FS::Vec3 p){return p.z-0.5;}),{100000,10,0},12};
}
void RunWork(Service& service,A::Action want)
{
    CHECK(service.Next().action==want);
    auto task=service.TakeCpuWork();
    CHECK(task && !service.TakeCpuWork());
    CHECK(service.CompleteCpu(std::move(*task).Run()));
}
void RunGpu(Service& service,Backend& backend,P::Cache& cache,A::Action want,
            A::Submission s,unsigned dispatches)
{
    CHECK(service.Next().action==want);
    List list(backend);
    CHECK(service.Record(&list,cache,s) && list.dispatches==dispatches);
    CHECK(!service.Completed(s.fence,true) && !service.Submitted({s.listSerial+1,s.fence}));
    CHECK(!service.Submitted(s) && !service.Executed({s.listSerial+1,s.fence}));
    CHECK(service.Executed(s) && !service.Executed(s) && !service.AbandonNeverSubmitted(s));
    CHECK(service.Submitted(s) && !service.Submitted(s));
    CHECK(!service.Completed(s.fence-1,true) && !service.Completed(s.fence,false));
    backend.Decay();
    CHECK(service.Completed(s.fence,true));
}
void ReadbackPolicy()
{
    namespace R=F::Readback;
    const auto grid=Plane(1).grid;
    std::array<B::TriangleRecord,2> raw{{
        {{0,0,0.5f,1},{1,0,0.5f,1},{0,1,0.5f,1}},
        {{1,0,0.5f,1},{1,1,0.5f,1},{0,1,0.5f,1}}}};
    const R::PackedView packed{raw.data(),sizeof(raw),sizeof(B::TriangleRecord),2};
    unsigned probes=0;
    const auto sample=[&](FS::Vec3 p){++probes;return p.z-0.5;};
    FS::Mesh old,trial;
    R::Statistics stats;
    CHECK(R::Decode(grid,packed,sample,old,stats)==R::Status::Ok && probes==36);
    const std::uint64_t bytes=stats.peakBytes;
    CHECK(bytes==432);
    probes=0;
    CHECK(F::Detail::DecodeCompletedReadback(grid,packed,sample,trial,{12,bytes})==R::Status::Ok);
    CHECK(trial.vertices.size()==6 && trial.indices==old.indices && probes==60);
    for (std::size_t i=0;i<old.vertices.size();++i)
    {
        CHECK(std::memcmp(&trial.vertices[i].position,&old.vertices[i].position,sizeof(FS::Vec3))==0);
        CHECK(std::memcmp(&trial.vertices[i].normal,&old.vertices[i].normal,sizeof(FS::Vec3))==0);
    }
    probes=0;
    FS::Mesh untouched;
    CHECK(F::Detail::DecodeCompletedReadback(grid,packed,sample,untouched,{12,bytes-1})==R::Status::LimitExceeded);
    CHECK(untouched.vertices.empty() && untouched.indices.empty());
    CHECK(probes==24); // indexed probes once; legacy rejects over budget before sampling
    probes=0;
    const auto invalid=[&](FS::Vec3){++probes;return std::numeric_limits<double>::quiet_NaN();};
    CHECK(F::Detail::DecodeCompletedReadback(grid,packed,invalid,trial,{})==R::Status::InvalidSample);
    CHECK(probes==1 && trial.indices==old.indices); // no retry on field or proof errors
    raw.back().b[3]=0;
    probes=0;
    CHECK(F::Detail::DecodeCompletedReadback(grid,packed,sample,trial,{})==R::Status::InvalidTriangle);
    CHECK(probes==0 && trial.indices==old.indices);
}

void GpuHappyAndFallback()
{
    Backend b; cacheDevice=&b.device;
    P::Cache cache;
    Service service(b);
    CHECK(service.Queue(Plane(1))==A::RequestResult::Accepted);
    RunWork(service,A::Action::StartSamples);
    RunGpu(service,b,cache,A::Action::RecordClassify,{1,20},4);
    CHECK((b.samples==std::vector<float>{-.5f,-.5f,-.5f,-.5f,.5f,.5f,.5f,.5f}));
    b.scan.total=2;
    RunGpu(service,b,cache,A::Action::RecordEmit,{2,21},5);
    RunGpu(service,b,cache,A::Action::RecordCompact,{3,22},2);
    CHECK(b.stats.objects.size()==1 && b.stats.packed==0);
    CHECK(service.Next().action==A::Action::Decode);
    auto task=service.TakeCpuWork();
    CHECK(task && !service.TakeCpuWork());
    auto ownedTask=std::move(*task);
    // Neither a moved-from task nor a moved-from completion may
    // consume the one accepted result of this worker.
    CHECK(!service.CompleteCpu(std::move(*task).Run()) && b.stats.packed==0);
    auto completion=std::move(ownedTask).Run();
    auto ownedCompletion=std::move(completion);
    CHECK(!service.CompleteCpu(std::move(completion)) && b.stats.packed==1);
    CHECK(service.CompleteCpu(std::move(ownedCompletion)));
    unsigned callbacks=0;
    CHECK(service.Publish(2,[&](const F::Result&){++callbacks;return true;})==A::PublishResult::Rejected);
    CHECK(service.Publish(1,[&](const F::Result& result) {
        ++callbacks; CHECK(result.via==F::Source::Gpu && !result.empty && result.mesh.indices.size()==6);
        CHECK(result.mesh.vertices.size()==4); // the two triangles share their common edge
        const auto& weldedA=result.mesh.vertices[result.mesh.indices[1]];
        CHECK(result.mesh.indices[1]==result.mesh.indices[3] && result.mesh.indices[2]==result.mesh.indices[5]);
        CHECK(weldedA.position.x==1 && weldedA.position.y==0 && weldedA.position.z==0.5);
        CHECK(std::abs(result.mesh.vertices.front().normal.z-1)<1e-12);
        return true;
    })==A::PublishResult::Published);
    CHECK(service.Displayed().revision==1 && callbacks==1 && b.stats.objects.empty());
    CHECK(service.Publish(1,[&](const F::Result&){++callbacks;return true;})==A::PublishResult::Rejected && callbacks==1);
    CHECK(service.Queue(Plane(2))==A::RequestResult::Accepted);
    RunWork(service,A::Action::StartSamples);
    enabled=false;
    List list(b);
    CHECK(!service.Record(&list,cache,{4,23}) && !list.methods);
    enabled=true;
    RunWork(service,A::Action::CpuFallback);
    CHECK(service.Publish(2,[&](const F::Result& result) {
        ++callbacks; CHECK(result.via==F::Source::Cpu && !result.empty && !result.mesh.indices.empty()); return false;
    })==A::PublishResult::Failed);
    CHECK(service.Displayed().revision==1 && service.Next().action==A::Action::ReportFailure);
    CHECK(service.AcknowledgeFailure(2) && service.Drained());
}
void OldAndEmpty()
{
    Backend b; cacheDevice=&b.device;
    P::Cache cache; Service service(b);
    CHECK(service.Queue(Plane(10))==A::RequestResult::Accepted);
    RunWork(service,A::Action::StartSamples);
    List list(b);
    CHECK(service.Record(&list,cache,{5,40}));
    CHECK(service.Queue(Plane(11))==A::RequestResult::Accepted && !service.TakeCpuWork());
    CHECK(!service.Completed(41,true) && b.stats.objects.size()==10 && b.stats.read==0);
    CHECK(service.Executed({5,40}) && service.Submitted({5,40}) && !service.Completed(39,true));
    b.Decay();
    CHECK(service.Completed(40,true) && b.stats.read==0 && b.stats.objects.empty());
    RunWork(service,A::Action::StartSamples);
    b.scan.total=0;
    RunGpu(service,b,cache,A::Action::RecordClassify,{6,41},4);
    CHECK(service.Next().action==A::Action::PublishEmpty);
    CHECK(service.Publish(11,[](const F::Result& result){CHECK(result.empty && result.mesh.indices.empty());return true;})==A::PublishResult::Published);
    CHECK(service.Displayed().revision==11 && service.Displayed().empty && b.stats.objects.empty());
    auto invalid=Plane(12);
    invalid.grid.cellsX=33;
    CHECK(service.Queue(std::move(invalid))==A::RequestResult::InvalidRequest);
    CHECK(service.Next().action==A::Action::ReportFailure && service.Displayed().revision==11);
    CHECK(service.AcknowledgeFailure(12));
    CHECK(service.Queue(Plane(13))==A::RequestResult::Accepted);
    RunWork(service,A::Action::StartSamples);
    List lost(b);
    CHECK(service.Record(&lost,cache,{7,42}));
    service.Shutdown();
    CHECK(!service.Drained() && !service.AbandonNeverSubmitted({7,43}));
    CHECK(service.AbandonNeverSubmitted({7,42}) && service.Drained() && b.stats.objects.empty());
}
void LateDecode()
{
    Backend b; cacheDevice=&b.device;
    b.scan.total=2;
    P::Cache cache; Service service(b);
    CHECK(service.Queue(Plane(30))==A::RequestResult::Accepted);
    RunWork(service,A::Action::StartSamples);
    RunGpu(service,b,cache,A::Action::RecordClassify,{1,20},4);
    RunGpu(service,b,cache,A::Action::RecordEmit,{2,21},5);
    RunGpu(service,b,cache,A::Action::RecordCompact,{3,22},2);
    auto original=service.TakeCpuWork();
    CHECK(original && b.stats.packed==0);
    CHECK(service.Queue(Plane(31))==A::RequestResult::Accepted && !service.TakeCpuWork());
    // Dots retains the real host's construct-only ownership chain:
    // optional Task -> async capture -> Completion -> checked delivery.
    auto worker=std::async(std::launch::async,[task=std::move(*original)]() mutable {
        return std::move(task).Run();
    });
    CHECK(service.CompleteCpu(worker.get()) && b.stats.packed==1 && b.stats.objects.empty());
    unsigned unexpected=0;
    CHECK(service.Publish(30,[&](const F::Result&){++unexpected;return true;})==A::PublishResult::Rejected);
    CHECK(unexpected==0 && service.Displayed().revision==0 && service.Next().action==A::Action::StartSamples);
    CHECK(service.Cancel(31) && service.Drained());
}

void ExecuteWithoutSignalAndDeviceLoss()
{
    for (unsigned mode=0;mode<2;++mode)
    {
        Backend b; cacheDevice=&b.device;
        P::Cache cache; Service service(b);
        CHECK(service.Queue(Plane(20))==A::RequestResult::Accepted);
        RunWork(service,A::Action::StartSamples);
        List list(b);
        CHECK(service.Record(&list,cache,{5,50}) && service.Executed({5,50}));
        CHECK(!service.AbandonNeverSubmitted({5,50}) && !service.Completed(60,true));
        CHECK(!service.RetireAfterConfirmedDrain() && b.stats.objects.size()==10);
        if (!mode)
        {
            service.Shutdown();
            CHECK(!service.Drained() && !service.AbandonNeverSubmitted({5,50}));
            CHECK(service.RetireAfterConfirmedDrain() && service.Drained() && b.stats.objects.empty());
        }
        else
        {
            b.device.health=-1;
            CHECK(service.Completed((std::numeric_limits<std::uint64_t>::max)(),false));
            CHECK(b.stats.objects.empty() && b.stats.read==0);
            RunWork(service,A::Action::CpuFallback);
            CHECK(service.Publish(20,[](const F::Result& r){return r.via==F::Source::Cpu;})==A::PublishResult::Published);
        }
    }
}
int main()
{
    ReadbackPolicy();
    GpuHappyAndFallback();
    OldAndEmpty();
    LateDecode();
    ExecuteWithoutSignalAndDeviceLoss();
    std::cout << "Field mesh bake service: PASS (" << checks << " checks)\n";
}
