// c++ -std=c++17 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_compact.cpp -o /tmp/test_field_mesh_gpu_compact
#include "rendering/field/fieldmeshgpucompact.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace C=UnifiedField::FieldMeshGpuCompact;
namespace E=UnifiedField::FieldMeshGpuEmit;
namespace B=UnifiedField::FieldMeshBudget;
namespace P=UnifiedField::FieldMeshGpuPipeline;
namespace F=UnifiedField::FieldMeshDispatch;

namespace
{
    unsigned checks=0;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while(false)
    constexpr auto Common=D3D12_RESOURCE_STATE_COMMON;
    constexpr auto Srv=D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto Uav=D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto Src=D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto Dst=D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto Generic=D3D12_RESOURCE_STATE_GENERIC_READ;
    constexpr auto MaxFence=(std::numeric_limits<std::uint64_t>::max)();
    enum Id : std::size_t { Work,CandidateOffsets,ActualOffsets,Source,Packed,Status,Zero,StatusReadback,PackedReadback,Count };
    enum class Op { Transition, Barrier, Copy, Dispatch };
    using State=D3D12_RESOURCE_STATES;
    using Consts=std::array<std::uint32_t,4>;
    using Tables=std::array<UINT64,7>;
    struct Event { Op op; std::size_t id; std::size_t src=0; UINT64 bytes=0; State state=Common; };
    struct Call { unsigned pass, groups; Consts constants; Tables tables; };
    struct Recorder final : ID3D12GraphicsCommandList {
        std::array<ID3D12Resource,Count>& buffers;
        std::array<State,Count> state{};
        std::vector<Event> events;
        std::vector<Call> calls;
        unsigned binds=0,pass=0;
        Consts constants{};
        Tables tables{};
        explicit Recorder(std::array<ID3D12Resource,Count>& b) : buffers(b) {}
        Id Index(ID3D12Resource* r) const {
            for (unsigned i=0;i<Count;++i) if (r==&buffers[i]) return static_cast<Id>(i);
            CHECK(false);
            return Count;
        }
        void ResourceBarrier(UINT n,const D3D12_RESOURCE_BARRIER* b) override {
            CHECK(n);
            for (UINT i=0;i<n;++i) {
                CHECK(b[i].Flags==D3D12_RESOURCE_BARRIER_FLAG_NONE);
                if (b[i].Type==D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                    const auto& t=b[i].Transition;
                    auto id=Index(t.pResource);
                    CHECK(id!=Zero && id!=StatusReadback && id!=PackedReadback);
                    CHECK(t.Subresource==D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
                    CHECK(t.StateBefore==state[id] && t.StateAfter!=t.StateBefore);
                    state[id]=t.StateAfter;
                    events.push_back({Op::Transition,id,0,0,t.StateAfter});
                } else {
                    CHECK(b[i].Type==D3D12_RESOURCE_BARRIER_TYPE_UAV);
                    auto id=Index(b[i].UAV.pResource);
                    CHECK(state[id]==Uav);
                    events.push_back({Op::Barrier,id});
                }
            }
        }
        void CopyBufferRegion(ID3D12Resource* d,UINT64 doff,ID3D12Resource* s,UINT64 soff,UINT64 bytes) override {
            const auto dst=Index(d),src=Index(s);
            CHECK(doff==0 && soff==0 && bytes>0 && state[dst]==Dst && (state[src]==Src || state[src]==Generic));
            events.push_back({Op::Copy,dst,src,bytes});
        }
        void SetComputeRootSignature(ID3D12RootSignature* root) override {
            CHECK(root && root->family==3);
            ++binds; constants={}; tables={};
        }
        void SetPipelineState(ID3D12PipelineState* pso) override { CHECK(pso); ++binds; pass=pso->pass; }
        void SetComputeRoot32BitConstants(UINT i,UINT n,const void* p,UINT offset) override {
            CHECK(i==0 && n==4 && offset==0);
            ++binds;
            const auto* words=static_cast<const std::uint32_t*>(p);
            for (unsigned j=0;j<4;++j) constants[j]=words[j];
        }
        void SetComputeRootDescriptorTable(UINT slot,D3D12_GPU_DESCRIPTOR_HANDLE gpu) override {
            CHECK(slot>=1 && slot<=6 && !tables[slot] && gpu.ptr);
            ++binds; tables[slot]=gpu.ptr;
        }
        void Dispatch(UINT groups,UINT y,UINT z) override {
            CHECK(groups && y==1 && z==1);
            calls.push_back({pass,groups,constants,tables});
            events.push_back({Op::Dispatch,pass});
        }
    };
    ID3D12Device* active=nullptr;
    ID3D12RootSignature compactRoot{3};
    std::array<ID3D12PipelineState,2> psos{{{6},{7}}};
    P::Pass missing=P::Pass::Count;
}

P::NativePass P::Cache::Get(ID3D12Device* d,Pass p) const noexcept
{
    const auto i=static_cast<unsigned>(p);
    return d==active && p!=missing && i>=6 && i<=7 ? NativePass{&compactRoot,&psos[i-6]} : NativePass{};
}
struct P::Cache::State {};
P::Cache::Cache() noexcept=default;
P::Cache::~Cache()=default;

namespace
{
    struct Fixture {
        ID3D12Device device,other;
        ID3D12DescriptorHeap heap;
        std::array<ID3D12Resource,Count> buffers{};
        Recorder list{buffers};
        P::Cache cache;
        E::Outputs emitted{};
        C::Job job{};
        C::PhaseLayout phase{};
        D3D12_GPU_DESCRIPTOR_HANDLE Gpu(unsigned i) const { return {heap.start.ptr+32*i}; }
        Fixture(B::Cells cells,std::uint32_t reserved,std::uint32_t packed) {
            active=&device; missing=P::Pass::Count;
            CHECK(C::Describe(cells,reserved,packed,phase));
            CHECK(E::Describe(cells,reserved,emitted.layout));
            emitted.candidateTotal=reserved;
            heap.device=list.device=&device;
            const std::array<UINT64,Count> sizes{{phase.actualWork.bytes,phase.candidateOffsets.bytes,phase.actualOffsets.bytes,
                phase.sourceTriangles.bytes,phase.packedTriangles.bytes,16,20,16,phase.packedTriangles.bytes}};
            for (Id i=Work;i<Count;i=static_cast<Id>(i+1)) {
                buffers[i].device=&device;
                buffers[i].desc.Width=sizes[i];
            }
            buffers[Packed].desc.Flags=buffers[Status].desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            buffers[Zero].type=D3D12_HEAP_TYPE_UPLOAD;
            buffers[StatusReadback].type=buffers[PackedReadback].type=D3D12_HEAP_TYPE_READBACK;
            list.state.fill(Common);
            list.state[Zero]=Generic;
            list.state[StatusReadback]=list.state[PackedReadback]=Dst;
            emitted.actualWork={&buffers[Work],Srv};
            emitted.candidateOffsets={&buffers[CandidateOffsets],Srv};
            emitted.actualOffsets={&buffers[ActualOffsets],Srv};
            emitted.triangles={&buffers[Source],Srv};
            const auto blocks=emitted.layout.actualScan.blockCount;
            job.completed={&emitted,{42,61},42,61,{0,phase.layout.cellCount},{0,blocks,packed,1,blocks}};
            job.heap=&heap;
            job.actualWork={Gpu(8)}; job.candidateOffsets={Gpu(2)}; job.actualOffsets={Gpu(9)}; job.sourceTriangles={Gpu(11)};
            job.packedTriangles={{&buffers[Packed],Common},{Gpu(4)}};
            job.status={{&buffers[Status],Common},{Gpu(6)}};
            job.zeroUpload=&buffers[Zero];
            job.statusReadback=&buffers[StatusReadback];
            job.packedReadback=&buffers[PackedReadback];
            job.budgetBytes=phase.payloadBytes;
        }
        C::Status Record(C::Outputs& out) { return C::Record(&device,&list,cache,job,out); }
    };
    void Verify(B::Cells cells,std::uint32_t reserved,std::uint32_t packed,std::uint32_t groups,bool reuse)
    {
        Fixture f(cells,reserved,packed);
        if (reuse) {
            f.job.packedTriangles.buffer.state=f.list.state[Packed]=Uav;
            f.job.status.buffer.state=f.list.state[Status]=Src;
        }
        C::Outputs out;
        CHECK(f.Record(out)==C::Status::Recorded);
        CHECK(f.list.calls.size()==2 && f.list.binds==18);
        for (unsigned i=0;i<2;++i) {
            const auto& v=f.list.calls[i];
            CHECK(v.pass==6+i && v.groups==groups);
            CHECK((v.constants==Consts{f.phase.layout.cellCount,reserved,packed,0}));
            CHECK((v.tables==Tables{0,f.Gpu(8).ptr,f.Gpu(2).ptr,f.Gpu(9).ptr,f.Gpu(11).ptr,f.Gpu(4).ptr,f.Gpu(6).ptr}));
        }
        const auto index=[&](std::size_t first,Op op,std::size_t id,State after=Common) {
            for (auto i=first;i<f.list.events.size();++i)
                if (f.list.events[i].op==op && f.list.events[i].id==id &&
                    (op!=Op::Transition || f.list.events[i].state==after)) return i;
            CHECK(false);
            return f.list.events.size();
        };
        const auto validate=index(0,Op::Dispatch,6),compact=index(validate+1,Op::Dispatch,7);
        for (const auto id : {Work,CandidateOffsets,ActualOffsets,Source})
            CHECK(index(0,Op::Transition,id,Srv)<validate);
        const auto clear=index(0,Op::Copy,Status);
        CHECK(clear<validate && f.list.events[clear].src==Zero && f.list.events[clear].bytes==16);
        CHECK(index(clear+1,Op::Transition,Status,Uav)<validate);
        CHECK(index(0,reuse ? Op::Barrier : Op::Transition,Packed,Uav)<validate);
        CHECK(index(validate+1,Op::Barrier,Status)<compact);
        CHECK(index(compact+1,Op::Transition,Packed,Src)<f.list.events.size()-2);
        CHECK(index(compact+1,Op::Transition,Status,Src)<f.list.events.size()-2);
        const auto& status=f.list.events[f.list.events.size()-2],payload=f.list.events.back();
        CHECK(status.op==Op::Copy && status.id==StatusReadback && status.src==Status && status.bytes==16);
        CHECK(payload.op==Op::Copy && payload.id==PackedReadback && payload.src==Packed && payload.bytes==48ull*packed);
        CHECK(out.candidateTotal==reserved && out.packedTotal==packed && out.layout.layout.cells==cells);
        CHECK(out.packedTriangles.resource==&f.buffers[Packed] && out.packedTriangles.state==Src);
        CHECK(out.status.resource==&f.buffers[Status] && out.status.state==Src);
        CHECK(out.statusReadback==&f.buffers[StatusReadback] && out.packedReadback==&f.buffers[PackedReadback]);
        CHECK(out.revision==42 && out.emittedFence==61);
        C::VerifiedReadback result;
        result.triangles=999;
        const B::CompactionStatusRecord proof{0,f.phase.layout.cellCount,f.phase.layout.cellCount,packed};
        CHECK(C::CheckReadback(&f.device,out,{42,61},42,62,proof,result)==C::Status::InvalidInput);
        CHECK(C::CheckReadback(&f.device,out,{42,62},42,61,proof,result)==C::Status::Pending);
        CHECK(C::CheckReadback(&f.device,out,{42,62},43,62,proof,result)==C::Status::Stale);
        CHECK(C::CheckReadback(&f.device,out,{42,62},42,MaxFence,proof,result)==C::Status::InvalidInput);
        for (const auto& invalid : {B::CompactionStatusRecord{1,proof.validatedCells,proof.completedCells,packed},
                                    B::CompactionStatusRecord{0,proof.validatedCells-1,proof.completedCells,packed},
                                    B::CompactionStatusRecord{0,proof.validatedCells,proof.completedCells-1,packed},
                                    B::CompactionStatusRecord{0,proof.validatedCells,proof.completedCells,packed-1}}) {
            CHECK(C::CheckReadback(&f.device,out,{42,62},42,62,invalid,result)==C::Status::InvalidCompactProof);
            CHECK(result.triangles==999);
        }
        CHECK(C::CheckReadback(&f.device,out,{42,62},42,62,proof,result)==C::Status::ReadyForDecode);
        CHECK(result.resource==&f.buffers[PackedReadback] && result.bytes==48ull*packed && result.triangles==packed);
        CHECK(result.ticket.revision==42 && result.ticket.fence==62);
        f.device.health=-1;
        CHECK(C::CheckReadback(&f.device,out,{42,62},42,62,proof,result)==C::Status::InvalidInput);
    }
    template<class M> void Reject(C::Status expected,M mutate)
    {
        Fixture f({257,1,1},333,111);
        C::Outputs out;
        out.packedTotal=123456;
        out.packedReadback=&f.buffers[Packed];
        mutate(f);
        CHECK(f.Record(out)==expected);
        CHECK(f.list.events.empty() && f.list.calls.empty() && !f.list.binds);
        CHECK(out.packedTotal==123456 && out.packedReadback==&f.buffers[Packed]);
    }
}

int main()
{
    using S=C::Status;
    Verify({1,1,1},1,1,1,false);
    Verify({16,16,1},434,11,4,true);
    Verify({257,1,1},333,111,5,false);
    Verify({64,64,64},64u*64u*64u*12u,64u*64u*64u*12u,4096,true);
    Reject(S::Empty,[](auto& f){f.job.completed.scan.total=0;f.job.heap=nullptr;f.job.packedTriangles.buffer.resource=nullptr;});
    Reject(S::Pending,[](auto& f){--f.job.completed.completedFence;});
    Reject(S::Stale,[](auto& f){++f.job.completed.requestedRevision;});
    Reject(S::InvalidEmissionProof,[](auto& f){f.job.completed.reservations.errorFlags=1;});
    Reject(S::InvalidEmissionProof,[](auto& f){--f.job.completed.reservations.validatedCells;});
    Reject(S::InvalidEmissionProof,[](auto& f){--f.job.completed.scan.scatteredBlocks;});
    Reject(S::InvalidEmissionProof,[](auto& f){f.job.completed.scan.total=f.emitted.candidateTotal+1;});
    Reject(S::InvalidInput,[](auto& f){f.job.completed.completedFence=MaxFence;});
    Reject(S::InvalidInput,[](auto& f){f.job.completed.ticket.fence=MaxFence;});
    Reject(S::InvalidInput,[](auto& f){f.list.device=&f.other;});
    Reject(S::PipelineUnavailable,[](auto&){missing=P::Pass::CompactMesh;});
    Reject(S::InvalidTable,[](auto& f){f.job.actualOffsets.gpu=f.job.candidateOffsets.gpu;});
    Reject(S::InvalidResource,[](auto& f){--f.buffers[PackedReadback].desc.Width;});
    Reject(S::InvalidResource,[](auto& f){f.buffers[Status].desc.Width=8;});
    Reject(S::InvalidResource,[](auto& f){f.job.statusReadback=f.job.packedReadback;});
    Reject(S::InvalidResource,[](auto& f){f.job.packedTriangles.buffer.resource=&f.buffers[Source];});
    Reject(S::BudgetExceeded,[](auto& f){--f.job.budgetBytes;});
    Reject(S::BudgetExceeded,[](auto& f){f.job.otherBytes=MaxFence;});
    C::PhaseLayout layout;
    CHECK(C::Describe({1,1,1},1,1,layout) && layout.payloadBytes==212);
    CHECK(!C::Describe({1,1,1},1,0,layout) && layout.payloadBytes==212);
    CHECK(!C::Describe({1,1,1},1,2,layout) && layout.payloadBytes==212);
    Fixture f({1,1,1},1,1);
    f.job.otherBytes=0x100000000ull;
    f.job.budgetBytes+=f.job.otherBytes;
    C::Outputs out;
    CHECK(f.Record(out)==S::Recorded);
    std::cout << "Field Mesh GPU compact and packed copy recording: PASS (" << checks << " checks)\n";
}
