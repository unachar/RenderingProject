// c++ -std=c++20 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_tail_storage.cpp -o /tmp/test_field_mesh_gpu_tail_storage
#include "rendering/field/fieldmeshgputailstorage.h"
#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <memory>
#include <unordered_set>
#include <vector>

namespace T=UnifiedField::FieldMeshGpuTailStorage;
namespace S=UnifiedField::FieldMeshGpuStorage;
namespace B=UnifiedField::FieldMeshBudget;
namespace P=UnifiedField::FieldMeshGpuPipeline;
namespace A=UnifiedField::FieldMeshGpuAsync;
using Status=T::Status;
using State=D3D12_RESOURCE_STATES;
constexpr auto Common=D3D12_RESOURCE_STATE_COMMON;
constexpr auto Uav=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto Src=D3D12_RESOURCE_STATE_COPY_SOURCE;
constexpr auto Dst=D3D12_RESOURCE_STATE_COPY_DEST;
constexpr auto Generic=D3D12_RESOURCE_STATE_GENERIC_READ;
constexpr auto Max=(std::numeric_limits<std::uint64_t>::max)();
unsigned checks=0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)

struct Resource;
struct Stats
{
    std::unordered_set<Resource*> live;
    unsigned views=0, marked=0, reads=0, writes=0, creates=0, leases=0, unmarkedFrees=0;
};
struct Resource final : ID3D12Resource
{
    Stats& counters;
    State state=Common;
    std::array<std::byte,20> upload{};
    Resource(Stats& tracker,ID3D12Device& d,S::BufferSpec spec) : counters(tracker)
    {
        device=&d; type=spec.heap; desc.Width=spec.bytes; desc.Flags=spec.flags;
        state=type==D3D12_HEAP_TYPE_UPLOAD ? Generic : type==D3D12_HEAP_TYPE_READBACK ? Dst : Common;
        counters.live.insert(this);
    }
    ~Resource() { counters.live.erase(this); }
};
struct Lease
{
    Stats& counters; D3D12_GPU_DESCRIPTOR_HANDLE gpu; bool marked=false;
    Lease(Stats& s,D3D12_GPU_DESCRIPTOR_HANDLE h) : counters(s),gpu(h) { ++s.views; }
    ~Lease(){ --counters.views; if (!marked) ++counters.unmarkedFrees; }
};
struct Backend
{
    using Buffer=std::unique_ptr<Resource>;
    using Descriptor=std::unique_ptr<Lease>;
    Stats stats;
    ID3D12Device device;
    ID3D12DescriptorHeap heap;
    std::uint64_t memory=32'000'000;
    unsigned failCreate=0, failLease=0, capacity=48;
    bool invalidAllocation=false, overflow=false, failRead=false, failWrite=false;
    B::ValidationStatus reservation{0,4};
    B::ScanStatusRecord emitted{0,1,7,1,1};
    B::CompactionStatusRecord compact{0,4,4,7};
    Backend(){ heap.device=&device; heap.desc.NumDescriptors=128; }
    bool Healthy() const { return !FAILED(device.health); }
    ID3D12Device* Device(){ return &device; }
    ID3D12DescriptorHeap* Heap(){ return &heap; }
    unsigned DescriptorCapacity() const { return capacity; }
    S::MemoryWindow Memory() const { return {memory,true}; }
    S::AllocationInfo Query(S::BufferSpec spec) const
    {
        if (invalidAllocation) return {spec.bytes,0};
        if (overflow) return {std::uint64_t{1}<<63,64};
        return {(spec.bytes+63)/64*64,64};
    }
    Buffer MakeBuffer(S::BufferSpec spec)
    {
        ++stats.creates;
        return stats.creates==failCreate ? nullptr : std::make_unique<Resource>(stats,device,spec);
    }
    Descriptor MakeView(S::ViewSpec v,const Buffer& b)
    {
        CHECK(b && b->desc.Width==v.count*(v.stride ? v.stride : 4ull));
        ++stats.leases;
        return stats.leases==failLease ? nullptr : std::make_unique<Lease>(stats,D3D12_GPU_DESCRIPTOR_HANDLE{
            heap.start.ptr+32*stats.leases});
    }
    static ID3D12Resource* Get(const Buffer& b){ return b.get(); }
    static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(const Descriptor& d){ return d->gpu; }
    static void MarkReferenced(Descriptor& d){ d->marked=true; ++d->counters.marked; }
    bool Write(const Buffer& b,const void* data,std::size_t size)
    {
        CHECK(b && b->type==D3D12_HEAP_TYPE_UPLOAD && b->desc.Width==size);
        ++stats.writes;
        if (size<=b->upload.size()) std::memcpy(b->upload.data(),data,size);
        return !failWrite;
    }
    bool Read(const Buffer& b,void* out,std::size_t size)
    {
        CHECK(b && b->type==D3D12_HEAP_TYPE_READBACK && b->desc.Width==size);
        ++stats.reads;
        if (failRead) return false;
        switch (size) {
        case 8: std::memcpy(out,&reservation,size); break;
        case 20: std::memcpy(out,&emitted,size); break;
        case 16: std::memcpy(out,&compact,size); break;
        default: CHECK(false);
        }
        return true;
    }
    void Decay()
    {
        for (auto* b:stats.live) if (b->type==D3D12_HEAP_TYPE_DEFAULT) b->state=Common;
    }
};

struct Recorder final : ID3D12GraphicsCommandList
{
    unsigned dispatch=0, binds=0, barriers=0;
    std::vector<UINT64> copies;
    explicit Recorder(Backend& b){ device=&b.device; }
    void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b) override
    {
        barriers+=n;
        for (UINT i=0;i<n;++i) {
            if (b[i].Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                auto* resource=static_cast<Resource*>(b[i].Transition.pResource);
                CHECK(resource->state==b[i].Transition.StateBefore);
                resource->state=b[i].Transition.StateAfter;
            } else {
                CHECK(static_cast<Resource*>(b[i].UAV.pResource)->state==Uav);
            }
        }
    }
    void CopyBufferRegion(ID3D12Resource* d,UINT64 doff,ID3D12Resource* s,UINT64 soff,UINT64 size) override
    {
        auto* dst=static_cast<Resource*>(d);
        auto* src=static_cast<Resource*>(s);
        CHECK(!doff && !soff && dst->state==Dst && (src->state==Src || src->state==Generic));
        CHECK(size<=dst->desc.Width && size<=src->desc.Width);
        copies.push_back(size);
    }
    void SetComputeRootSignature(ID3D12RootSignature*) override { ++binds; }
    void SetPipelineState(ID3D12PipelineState*) override { ++binds; }
    void SetComputeRoot32BitConstants(UINT,UINT,const void*,UINT) override { ++binds; }
    void SetComputeRootDescriptorTable(UINT,D3D12_GPU_DESCRIPTOR_HANDLE) override { ++binds; }
    void Dispatch(UINT x,UINT y,UINT z) override { CHECK(x && y==1 && z==1); ++dispatch; }
    bool Untouched() const { return !dispatch && !binds && !barriers && copies.empty(); }
};

ID3D12Device* cacheDevice=nullptr;
P::Pass missing=P::Pass::Count;
std::array<ID3D12RootSignature,4> root{{{0},{1},{2},{3}}};
std::array<ID3D12PipelineState,8> pso{{{0},{1},{2},{3},{4},{5},{6},{7}}};
struct P::Cache::State {};
P::Cache::Cache() noexcept=default;
P::Cache::~Cache()=default;
P::NativePass P::Cache::Get(ID3D12Device* d,Pass p) const noexcept
{
    auto i=static_cast<unsigned>(p);
    return d==cacheDevice && i<pso.size() && p!=missing ? NativePass{&root[static_cast<unsigned>(P::Describe(p)->family)],&pso[i]} : NativePass{};
}
using Tail=T::Owner<Backend>;
constexpr S::Limits Limits{50'000,123,45};

Tail::EmitSeed Seed(Backend& b)
{
    Tail::EmitSeed seed;
    seed.cells={2,2,1}; seed.revision=9; seed.reserved=23; seed.triangleLimit=24;
    seed.ticket={9,41}; seed.completedFence=41; seed.scan={0,1,23,1,1};
    const S::BufferSpec s{72,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_NONE};
    const S::BufferSpec c{32,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    const S::BufferSpec o{16,D3D12_HEAP_TYPE_DEFAULT,D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS};
    seed.samples=b.MakeBuffer(s); seed.candidates=b.MakeBuffer(c); seed.offsets=b.MakeBuffer(o);
    seed.sampleSrv=b.MakeView({S::Buffer::Samples,P::ViewKind::StructuredSrv,18,4},seed.samples);
    seed.candidateSrv=b.MakeView({S::Buffer::Candidates,P::ViewKind::StructuredSrv,4,8},seed.candidates);
    b.MarkReferenced(seed.sampleSrv); b.MarkReferenced(seed.candidateSrv);
    seed.physicalBytes=b.Query(s).bytes+b.Query(c).bytes+b.Query(o).bytes;
    return seed;
}
void Happy()
{
    Backend b; cacheDevice=&b.device;
    Tail t(b); auto seed=Seed(b); P::Cache cache; Recorder emit(b),compact(b); Tail::DecodeSeed out;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::Prepared && !seed.samples);
    CHECK(t.AllocatedBytes()==2048 && b.stats.live.size()==14 && b.stats.views==12 && b.stats.writes==1);
    CHECK(t.Record(&emit,cache,{3,42})==Status::Recorded && emit.dispatch==5);
    CHECK((emit.copies==std::vector<UINT64>{8,20,8,20}));
    CHECK(!t.Submitted({4,42}) && !t.Submitted({3,43}));
    CHECK(t.Poll(9,50,out)==Status::Pending && !b.stats.reads && b.stats.live.size()==14);
    CHECK(t.Submitted({3,42}) && !t.Submitted({3,42}));
    CHECK(t.Poll(9,41,out)==Status::Pending && t.Poll(9,Max,out)==Status::Pending && !b.stats.reads);
    b.Decay();
    CHECK(t.Poll(9,42,out)==Status::ReadyForCompact && t.PackedCount()==7 && b.stats.reads==2);
    CHECK(b.stats.live.size()==5 && b.stats.views==2 && !out.readback);
    const unsigned creates=b.stats.creates;
    CHECK(t.PrepareCompact(9,{500,0,0})==Status::BudgetExceeded && b.stats.creates==creates);
    CHECK(t.PrepareCompact(9,Limits)==Status::Prepared && b.stats.live.size()==9);
    CHECK(t.Record(&compact,cache,{4,42})==Status::InvalidInput && compact.Untouched());
    CHECK(t.Record(&compact,cache,{3,43})==Status::InvalidInput && compact.Untouched());
    CHECK(t.Record(&compact,cache,{4,43})==Status::Recorded && compact.dispatch==2);
    CHECK((compact.copies==std::vector<UINT64>{16,16,336}));
    CHECK(t.Submitted({4,43}) && t.Poll(9,42,out)==Status::Pending);
    b.Decay();
    CHECK(t.Poll(9,43,out)==Status::ReadyForDecode);
    CHECK(out.readback && out.bytes==336 && out.triangles==7 && out.ticket.revision==9 && out.ticket.fence==43);
    CHECK(b.stats.live.size()==1 && !b.stats.views && t.AllocatedBytes()==0 && b.stats.reads==3);
}
void Rejections()
{
    for (unsigned i=1;i<=11;++i) {
        Backend b; Tail t(b); auto seed=Seed(b); b.failCreate=3+i;
        CHECK(t.PrepareEmit(seed,9,Limits)==Status::AllocationFailed && seed.samples && b.stats.live.size()==3);
        CHECK(b.stats.views==2);
    }
    for (unsigned i=1;i<=10;++i) {
        Backend b; Tail t(b); auto seed=Seed(b); b.failLease=2+i;
        CHECK(t.PrepareEmit(seed,9,Limits)==Status::DescriptorUnavailable && seed.samples && b.stats.live.size()==3);
        CHECK(b.stats.views==2 && b.stats.unmarkedFrees==i-1);
    }
    Backend b; Tail t(b); auto seed=Seed(b);
    seed.scan.scatteredBlocks=0;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::Rejected && b.stats.creates==3);
    seed.scan.scatteredBlocks=1;
    CHECK(t.PrepareEmit(seed,10,Limits)==Status::Stale && b.stats.creates==3);
    --seed.offsets->desc.Width;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::InvalidInput && b.stats.creates==3);
    ++seed.offsets->desc.Width;
    b.invalidAllocation=true;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::AllocationFailed && b.stats.creates==3);
    b.invalidAllocation=false; b.memory=100;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::BudgetExceeded && b.stats.creates==3);
    b.memory=32'000'000; b.failWrite=true;
    CHECK(t.PrepareEmit(seed,9,Limits)==Status::UploadFailed && seed.samples && b.stats.live.size()==3);
}
void CancelAndCorruption()
{
    for (unsigned test=0;test<5;++test) {
        Backend b; cacheDevice=&b.device;
        Tail t(b); auto seed=Seed(b); P::Cache cache; Recorder e(b),c(b); Tail::DecodeSeed out;
        CHECK(t.PrepareEmit(seed,9,Limits)==Status::Prepared);
        if (test==0) {
            missing=P::Pass::EmitMesh;
            CHECK(t.Record(&e,cache,{1,45})==Status::Unavailable && e.Untouched());
            missing=P::Pass::Count;
            t.Cancel();
            CHECK(b.stats.live.empty() && b.stats.views==0 && b.stats.unmarkedFrees==10);
            continue;
        }
        CHECK(t.Record(&e,cache,{1,45})==Status::Recorded);
        if (test==1) {
            t.Cancel();
            CHECK(t.Poll(10,47,out)==Status::Pending && b.stats.live.size()==14);
            CHECK(!t.RetireAfterQueueDrainedOrDeviceLost(false));
            CHECK(t.Submitted({1,45}) && t.Poll(10,44,out)==Status::Pending);
            CHECK(t.Poll(10,45,out)==Status::Stale && b.stats.live.empty() && !b.stats.reads);
            continue;
        }
        CHECK(t.Submitted({1,45}));
        b.Decay();
        if (test==2) {
            b.emitted.total=0;
            CHECK(t.Poll(9,45,out)==Status::Empty && b.stats.live.empty());
            CHECK(t.PrepareCompact(9,Limits)==Status::InvalidInput && !out.readback);
            continue;
        }
        CHECK(t.Poll(9,45,out)==Status::ReadyForCompact);
        CHECK(t.PrepareCompact(9,Limits)==Status::Prepared);
        CHECK(t.Record(&c,cache,{2,46})==Status::Recorded);
        if (test==3) {
            b.device.health=-1;
            CHECK(t.Poll(9,Max,out)==Status::DeviceLost && !out.readback && b.stats.live.empty());
            continue;
        }
        CHECK(t.Submitted({2,46}));
        b.compact.writtenTriangles=6;
        CHECK(t.Poll(9,46,out)==Status::Rejected && !out.readback && b.stats.live.empty());
    }
}
void RealClassifyReceiptAndCompactRollback()
{
    Backend b; cacheDevice=&b.device;
    S::Owner<Backend> classifier(b);
    Tail t(b); P::Cache cache; Recorder classify(b),emit(b),compact(b); Tail::DecodeSeed out; Tail::EmitSeed seed;
    std::array<float,18> samples{0,-1,2};
    CHECK(classifier.Prepare({{2,2,1},24,9,Limits,samples})==S::Status::Prepared);
    CHECK(classifier.Record(&classify,cache,41)==UnifiedField::FieldMeshGpuClassify::Status::Recorded);
    CHECK(classifier.Submitted(41));
    b.Decay();
    b.emitted={0,1,23,1,1};
    CHECK(classifier.Poll(9,42,seed)==S::Status::Ready);
    CHECK(seed.ticket.fence==41 && seed.completedFence==42 && seed.scan.total==23 &&
          seed.scan.scannedBlocks==1 && seed.triangleLimit==24);
    constexpr std::uint64_t phase=2048;
    CHECK(t.PrepareEmit(seed,9,{phase+Limits.retained-1,Limits.retained,45})==Status::BudgetExceeded);
    b.memory=phase-seed.physicalBytes+45;
    CHECK(t.PrepareEmit(seed,9,{phase+Limits.retained,Limits.retained,45})==Status::Prepared);
    CHECK(t.Record(&emit,cache,{7,42})==Status::InvalidInput && emit.Untouched());
    CHECK(t.Record(&emit,cache,{7,43})==Status::Recorded && t.Submitted({7,43}));
    b.Decay();
    b.emitted={0,1,7,1,1};
    CHECK(t.Poll(9,43,out)==Status::ReadyForCompact && b.stats.live.size()==5 && b.stats.views==2);
    b.memory=32'000'000;
    for (unsigned i=1;i<=4;++i) {
        b.failCreate=b.stats.creates+i;
        CHECK(t.PrepareCompact(9,Limits)==Status::AllocationFailed && b.stats.live.size()==5 && b.stats.views==2);
    }
    b.failCreate=0;
    for (unsigned i=1;i<=4;++i) {
        b.failLease=b.stats.leases+i;
        CHECK(t.PrepareCompact(9,Limits)==Status::DescriptorUnavailable && b.stats.live.size()==5 && b.stats.views==2);
    }
    b.failLease=0;
    CHECK(t.PrepareCompact(9,Limits)==Status::Prepared && t.Record(&compact,cache,{8,44})==Status::Recorded);
    CHECK(t.Submitted({8,44}));
    b.failRead=true;
    CHECK(t.Poll(9,44,out)==Status::ReadbackFailed && b.stats.live.empty() && !out.readback);
}

int main()
{
    Happy();
    Rejections();
    CancelAndCorruption();
    RealClassifyReceiptAndCompactRollback();
    std::cout << "Field mesh GPU tail storage: PASS (" << checks << " checks)\n";
}
