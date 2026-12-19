// D3D12 contract/mock test; neither allocates GPU memory nor submits real commands.
// c++ -std=c++20 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_storage.cpp -o /tmp/test_field_mesh_gpu_storage
#include "rendering/field/fieldmeshgpuclassifystorage.h"
#include "rendering/editordescriptorpool.h"

#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <vector>

namespace S = UnifiedField::FieldMeshGpuStorage;
namespace C = UnifiedField::FieldMeshGpuClassify;
namespace P = UnifiedField::FieldMeshGpuPipeline;
namespace B = UnifiedField::FieldMeshBudget;

namespace
{
    unsigned checks = 0;
#define CHECK(...) do { ++checks; if (!(__VA_ARGS__)) { std::fprintf(stderr, "Line %d: %s\n", __LINE__, #__VA_ARGS__); std::exit(1); } } while (false)
    struct Counts { unsigned resources{}, descriptors{}, marked{}, delayed{}, released{}, reads{}; };
    struct Resource : ID3D12Resource
    {
        Counts* counter;
        std::vector<std::byte> contents;
        D3D12_RESOURCE_STATES state;
        Resource(Counts& c, ID3D12Device& d, S::BufferSpec s) : counter(&c), contents(s.bytes)
        {
            ++c.resources; device = &d; desc.Width = s.bytes; desc.Flags = s.flags; type = s.heap;
            state = type==D3D12_HEAP_TYPE_UPLOAD ? D3D12_RESOURCE_STATE_GENERIC_READ :
                    type==D3D12_HEAP_TYPE_READBACK ? D3D12_RESOURCE_STATE_COPY_DEST : D3D12_RESOURCE_STATE_COMMON;
        }
        ~Resource() { --counter->resources; }
    };
    struct Lease
    {
        Counts* counter;
        D3D12_GPU_DESCRIPTOR_HANDLE gpu;
        bool marked = false;
        Lease(Counts& c, D3D12_GPU_DESCRIPTOR_HANDLE handle) : counter(&c), gpu(handle) { ++c.descriptors; }
        ~Lease() { --counter->descriptors; ++(marked ? counter->delayed : counter->released); }
    };
    struct Backend
    {
        using Buffer = std::unique_ptr<Resource>;
        using Descriptor = std::unique_ptr<Lease>;
        Counts counts;
        ID3D12Device device;
        ID3D12DescriptorHeap heap;
        std::vector<S::BufferSpec> allocations;
        std::array<Resource*,10> objects{};
        std::vector<S::ViewSpec> views;
        unsigned allocationLimit = 10, descriptorLimit = 8, descriptorCapacity = 8, writes = 0;
        bool memoryValid = true, badAllocationInfo = false, overflow = false, readFail = false, writeFail = false;
        std::uint64_t headroom = 10'000'000;
        B::ScanStatusRecord proof{0,1,13,1,1};
        Backend() { heap.device = &device; }
        bool Healthy() const { return device.health >= 0; }
        ID3D12Device* Device() { return &device; }
        ID3D12DescriptorHeap* Heap() { return &heap; }
        unsigned DescriptorCapacity() const { return descriptorCapacity; }
        S::MemoryWindow Memory() const { return {headroom,memoryValid}; }
        S::AllocationInfo Query(const S::BufferSpec& s) const
        {
            if (badAllocationInfo) return {s.bytes,0};
            if (overflow) return {std::uint64_t{1} << 63,1};
            return {s.bytes + (s.heap == D3D12_HEAP_TYPE_DEFAULT ? 512 : 1024), 1};
        }
        Buffer MakeBuffer(S::BufferSpec spec)
        {
            allocations.push_back(spec);
            if (allocations.size() > allocationLimit)
                return {};
            auto object=std::make_unique<Resource>(counts,device,spec);
            objects[allocations.size()-1]=object.get();
            return object;
        }
        Descriptor MakeView(S::ViewSpec spec, const Buffer& res)
        {
            CHECK(res && res->desc.Width >= spec.count * (spec.stride ? spec.stride : 4u));
            views.push_back(spec);
            return views.size() <= descriptorLimit ?
                std::make_unique<Lease>(counts,D3D12_GPU_DESCRIPTOR_HANDLE{heap.start.ptr+32*views.size()}) : nullptr;
        }
        static ID3D12Resource* Get(const Buffer& buffer) { return buffer.get(); }
        static D3D12_GPU_DESCRIPTOR_HANDLE Gpu(const Descriptor& desc) { return desc->gpu; }
        static void MarkReferenced(Descriptor& desc) { CHECK(!desc->marked); desc->marked=true; ++desc->counter->marked; }
        bool Write(const Buffer& buffer,const void* source,std::size_t bytes)
        {
            ++writes;
            CHECK(buffer && buffer->type==D3D12_HEAP_TYPE_UPLOAD && bytes==buffer->contents.size());
            std::memcpy(buffer->contents.data(),source,bytes);
            return !writeFail;
        }
        bool Read(const Buffer& buffer,void* target,std::size_t bytes)
        {
            ++counts.reads;
            CHECK(buffer && buffer->type==D3D12_HEAP_TYPE_READBACK && bytes==sizeof(proof));
            std::memcpy(target,&proof,bytes);
            return !readFail;
        }
    };
    ID3D12Device* cacheDevice = nullptr;
    P::Pass missing = P::Pass::Count;
    ID3D12RootSignature classify{0}, scan{1};
    std::array<ID3D12PipelineState,4> psos{{{0},{1},{2},{3}}};

    struct Commands : ID3D12GraphicsCommandList
    {
        struct Copy { Resource* dst; Resource* src; std::uint64_t bytes; unsigned at; };
        std::vector<Copy> copies;
        unsigned barriers{}, dispatches{}, bindings{};
        void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* items) override
        {
            barriers+=n;
            for (UINT i=0;i<n;++i) {
                const auto& b=items[i];
                if (b.Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                    auto& state=static_cast<Resource*>(b.Transition.pResource)->state;
                    CHECK(state==b.Transition.StateBefore && state!=b.Transition.StateAfter);
                    state=b.Transition.StateAfter;
                } else {
                    CHECK(b.Type==D3D12_RESOURCE_BARRIER_TYPE_UAV &&
                          static_cast<Resource*>(b.UAV.pResource)->state==D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
                }
            }
        }
        void CopyBufferRegion(ID3D12Resource* dst,UINT64 dstOffset,ID3D12Resource* src,UINT64 srcOffset,UINT64 bytes) override
        {
            CHECK(dstOffset==0 && srcOffset==0);
            auto* d=static_cast<Resource*>(dst);
            auto* s=static_cast<Resource*>(src);
            CHECK(d->state==D3D12_RESOURCE_STATE_COPY_DEST &&
                  (s->state==D3D12_RESOURCE_STATE_COPY_SOURCE || s->state==D3D12_RESOURCE_STATE_GENERIC_READ));
            CHECK(bytes==d->desc.Width && bytes==s->desc.Width);
            copies.push_back({d,s,bytes,dispatches});
        }
        void SetComputeRootSignature(ID3D12RootSignature*) override { ++bindings; }
        void SetPipelineState(ID3D12PipelineState*) override { ++bindings; }
        void SetComputeRoot32BitConstants(UINT,UINT,const void*,UINT) override { ++bindings; }
        void SetComputeRootDescriptorTable(UINT,D3D12_GPU_DESCRIPTOR_HANDLE) override { ++bindings; }
        void Dispatch(UINT x,UINT y,UINT z) override { CHECK(x>0 && y==1 && z==1); ++dispatches; }
        bool Untouched() const { return copies.empty() && !barriers && !dispatches && !bindings; }
    };
    using Owner = S::Owner<Backend>;
    using Status = S::Status;
    using Prepare = S::Request;
    std::array<float,12> samples{-1,2,3,4,5,6,7,8,9,10,11,12}; // 2x1x1 cells, X-fastest.
    std::array<float,16> moreSamples{};
    Prepare request{{2,1,1}, 24, 9, {10000,10,20}, samples};
}
struct P::Cache::State {};
P::Cache::Cache() noexcept = default;
P::Cache::~Cache() = default;
P::NativePass P::Cache::Get(ID3D12Device* d,Pass p) const noexcept
{
    const auto i=static_cast<unsigned>(p);
    return d==cacheDevice && i<4 && p!=missing ? NativePass{i==0?&classify:&scan,&psos[i]} : NativePass{};
}
int main()
{
    EditorDescriptorPool pool(1);
    const auto first = pool.Allocate();
    CHECK(first && pool.ReleaseUnsubmitted(*first) && pool.Available()==1);
    CHECK(!pool.ReleaseUnsubmitted(*first) && pool.Allocate()==first);
    CHECK(pool.Retire(*first,13) && !pool.ReleaseUnsubmitted(*first));
    pool.Collect(12); CHECK(pool.Available()==0);
    pool.Collect(13); CHECK(pool.Allocate()==first);

    for (unsigned stage=0;stage<10;++stage) {
        Backend fail; fail.allocationLimit=stage;
        Owner owner(fail);
        CHECK(owner.Prepare(request)==Status::AllocationFailed && fail.counts.resources==0 &&
              fail.counts.descriptors==0 && fail.counts.reads==0);
    }
    for (unsigned stage=0;stage<8;++stage) {
        Backend fail; fail.descriptorLimit=stage;
        Owner owner(fail);
        CHECK(owner.Prepare(request)==Status::DescriptorUnavailable && fail.counts.resources==0 &&
              fail.counts.descriptors==0 && fail.counts.released==stage && fail.counts.delayed==0);
    }
    {
        Backend fail; Owner owner(fail);
        auto bad=request; bad.samples=moreSamples;
        CHECK(owner.Prepare(bad)==Status::InvalidInput && fail.allocations.empty());
        bad=request; const auto value=samples[0]; samples[0]=std::numeric_limits<float>::infinity();
        CHECK(owner.Prepare(bad)==Status::InvalidInput && fail.allocations.empty());
        samples[0]=value;
        fail.badAllocationInfo=true;
        CHECK(owner.Prepare(request)==Status::AllocationFailed && fail.allocations.empty());
        fail.badAllocationInfo=false; fail.overflow=true;
        CHECK(owner.Prepare(request)==Status::BudgetExceeded && fail.allocations.empty());
        fail.overflow=false; fail.memoryValid=false;
        CHECK(owner.Prepare(request)==Status::BudgetExceeded && fail.allocations.empty());
        fail.memoryValid=true; fail.headroom=30;
        CHECK(owner.Prepare(request)==Status::BudgetExceeded && fail.allocations.empty());
        fail.headroom=10000; bad=request; bad.limits.hard=30;
        CHECK(owner.Prepare(bad)==Status::BudgetExceeded && fail.allocations.empty());
        fail.descriptorCapacity=7;
        CHECK(owner.Prepare(request)==Status::DescriptorUnavailable && fail.allocations.empty());
        fail.descriptorCapacity=8; fail.writeFail=true;
        CHECK(owner.Prepare(request)==Status::UploadFailed && fail.counts.resources==0 && fail.counts.descriptors==0);
    }
    Backend gpu; Owner owner(gpu); Commands list; P::Cache cache;
    list.device=cacheDevice=&gpu.device;
    CHECK(owner.Prepare(request)==Status::Prepared && owner.Prepare(request)==Status::Busy);
    CHECK(gpu.allocations.size()==10 && gpu.views.size()==8 && gpu.writes==2 && gpu.counts.marked==0);
    const std::array<std::uint64_t,10> widths{48,16,8,4,4,8,20,20,48,20};
    std::uint64_t logical=0, rounded=0;
    for(unsigned i=0;i<10;++i) {
        CHECK(gpu.allocations[i].bytes==widths[i]);
        logical+=widths[i]; rounded+=gpu.Query(gpu.allocations[i]).bytes;
    }
    CHECK(owner.AllocatedBytes()==rounded && rounded>logical);
    CHECK(gpu.views.back().kind==P::ViewKind::RawUav && gpu.views.back().count==5 && gpu.views.back().stride==0);
    CHECK(owner.Record(&list,cache,0)==C::Status::InvalidInput && list.Untouched());
    missing=P::Pass::ScatterOffsets;
    CHECK(owner.Record(&list,cache,5)==C::Status::PipelineUnavailable && list.Untouched() && gpu.counts.marked==0);
    missing=P::Pass::Count;
    --gpu.objects[8]->desc.Width;
    CHECK(owner.Record(&list,cache,5)==C::Status::InvalidResource && list.Untouched() && gpu.counts.marked==0);
    ++gpu.objects[8]->desc.Width;
    gpu.objects[8]->type=D3D12_HEAP_TYPE_READBACK;
    CHECK(owner.Record(&list,cache,5)==C::Status::InvalidResource && list.Untouched() && gpu.counts.marked==0);
    gpu.objects[8]->type=D3D12_HEAP_TYPE_UPLOAD;
    const auto immutable=samples;
    samples[0]=100.f;
    CHECK(owner.Record(&list,cache,5)==C::Status::Recorded && list.dispatches==4 && list.copies.size()==3);
    CHECK(list.copies[0].at==0 && list.copies[0].bytes==48 &&
          std::memcmp(list.copies[0].src->contents.data(),immutable.data(),48)==0);
    samples=immutable;
    CHECK(list.copies[1].at==0 && list.copies[1].bytes==20 &&
          list.copies[1].src->contents==std::vector<std::byte>(20));
    CHECK(list.copies[2].at==4 && gpu.counts.marked==8);
    Owner::EmitSeed seed;
    CHECK(owner.Poll(9,9,seed)==Status::Pending && gpu.counts.reads==0);
    CHECK(!owner.RetireAfterQueueDrainedOrDeviceLost(false) && gpu.counts.resources==10);
    CHECK(!owner.Submitted(6) && owner.Submitted(5));
    CHECK(owner.Poll(9,4,seed)==Status::Pending && gpu.counts.reads==0);
    CHECK(owner.Poll(9,(std::numeric_limits<std::uint64_t>::max)(),seed)==Status::Pending && gpu.counts.reads==0);
    CHECK(owner.Poll(9,5,seed)==Status::Ready && gpu.counts.reads==1 && seed.reserved==13 &&
          seed.revision==9 && seed.physicalBytes==48+16+8+3*512 && gpu.counts.resources==3 && gpu.counts.descriptors==2);
    seed={}; CHECK(gpu.counts.resources==0 && gpu.counts.descriptors==0 && gpu.counts.delayed==8);

    {
        Backend b; Owner job(b);
        auto exact=request;
        exact.limits.hard=rounded+request.limits.retained;
        b.headroom=rounded+request.limits.pendingLocal;
        --exact.limits.hard;
        CHECK(job.Prepare(exact)==Status::BudgetExceeded && b.allocations.empty());
        ++exact.limits.hard; --b.headroom;
        CHECK(job.Prepare(exact)==Status::BudgetExceeded && b.allocations.empty());
        ++b.headroom;
        CHECK(job.Prepare(exact)==Status::Prepared);
        job.Cancel();
        CHECK(b.counts.resources==0 && b.counts.descriptors==0 && b.counts.released==8 && b.counts.delayed==0);
    }

    for (unsigned mode=0;mode<5;++mode) {
        Backend b; Owner job(b); Commands cmd; cmd.device=cacheDevice=&b.device;
        CHECK(job.Prepare(request)==Status::Prepared && job.Record(&cmd,cache,11)==C::Status::Recorded);
        CHECK(job.Submitted(11));
        auto rev=request.revision;
        if (mode==0) job.Cancel();
        if (mode==1) ++rev;
        if (mode==2) b.device.health=-1;
        if (mode==3) b.readFail=true;
        if (mode==4) b.proof.total=0;
        if (mode!=2) CHECK(job.Poll(rev,10,seed)==Status::Pending && b.counts.resources==10 && b.counts.reads==0);
        const std::array<Status,5> outcomes{Status::Stale,Status::Stale,Status::DeviceLost,Status::ReadbackFailed,Status::Empty};
        CHECK(job.Poll(rev,11,seed)==outcomes[mode] && !seed.reserved &&
              b.counts.reads==unsigned(mode>=3) && b.counts.resources==0);
    }
    std::printf("Field mesh classification storage: %u checks passed\n",checks);
}
