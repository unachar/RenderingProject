// c++ -std=c++17 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_emit.cpp -o /tmp/test_field_mesh_gpu_emit
#include "rendering/field/fieldmeshgpuemit.h"
#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <vector>

namespace E = UnifiedField::FieldMeshGpuEmit;
namespace C = UnifiedField::FieldMeshGpuClassify;
namespace P = UnifiedField::FieldMeshGpuPipeline;
namespace B = UnifiedField::FieldMeshBudget;
namespace F = UnifiedField::FieldMeshDispatch;

namespace
{
    unsigned checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::cerr << __LINE__ << ": " << #expr << '\n'; std::exit(1); } } while(false)
    constexpr auto Common = D3D12_RESOURCE_STATE_COMMON;
    constexpr auto Srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr auto Uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr auto Src = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr auto Dst = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr auto Generic = D3D12_RESOURCE_STATE_GENERIC_READ;
    using State = D3D12_RESOURCE_STATES;
    enum Id : std::size_t { Samples, Candidates, CandidateOffsets, Triangles, Work, ReserveStatus,
        Local, Totals, Bases, Offsets, ScanStatus, Zero, ReserveReadback, ScanReadback, Count };
    enum class Op { Transition, Order, Copy, Dispatch };
    struct Event { Op op; std::size_t id; std::size_t source = 0; UINT64 bytes = 0; State after = Common; };
    using Words = std::array<std::uint32_t, 4>;
    using Tables = std::array<UINT64, 7>;
    struct Call { unsigned pass, family, groups; Words words; Tables tables; };
    struct Recorder final : ID3D12GraphicsCommandList {
        std::array<ID3D12Resource, Count>& buffers;
        std::array<State, Count> states{};
        std::vector<Event> events;
        std::vector<Call> calls;
        Words words{};
        Tables tables{};
        unsigned pass = 0, family = 0, binds = 0;
        explicit Recorder(std::array<ID3D12Resource, Count>& b) : buffers(b) {}
        Id Index(ID3D12Resource* r) const {
            for (std::size_t i=0;i<Count;++i)
                if (r == &buffers[i]) return static_cast<Id>(i);
            CHECK(false);
            return Count;
        }
        void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* b) override {
            CHECK(n != 0);
            for (UINT i=0;i<n;++i) {
                CHECK(b[i].Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE);
                if (b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                    const auto& t=b[i].Transition;
                    const auto id=Index(t.pResource);
                    CHECK(id != Zero && id != ReserveReadback && id != ScanReadback);
                    CHECK(t.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
                    CHECK(states[id] == t.StateBefore && t.StateBefore != t.StateAfter);
                    states[id]=t.StateAfter;
                    events.push_back({Op::Transition,id,0,0,t.StateAfter});
                } else {
                    CHECK(b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_UAV);
                    const auto id=Index(b[i].UAV.pResource);
                    CHECK(states[id] == Uav);
                    events.push_back({Op::Order,id});
                }
            }
        }
        void CopyBufferRegion(ID3D12Resource* dst, UINT64 d, ID3D12Resource* src, UINT64 s, UINT64 bytes) override {
            auto dstId=Index(dst), srcId=Index(src);
            CHECK(d == 0 && s == 0 && states[dstId] == Dst && (states[srcId] == Src || states[srcId] == Generic));
            events.push_back({Op::Copy,dstId,srcId,bytes});
        }
        void SetComputeRootSignature(ID3D12RootSignature* root) override {
            CHECK(root);
            ++binds; family=root->family; words={}; tables={};
        }
        void SetPipelineState(ID3D12PipelineState* pso) override { CHECK(pso); ++binds; pass=pso->pass; }
        void SetComputeRoot32BitConstants(UINT p, UINT n, const void* values, UINT offset) override {
            CHECK(p == 0 && n == 4 && offset == 0);
            ++binds;
            const auto* wordsIn = static_cast<const std::uint32_t*>(values);
            for (unsigned i=0;i<4;++i) words[i]=wordsIn[i];
        }
        void SetComputeRootDescriptorTable(UINT slot,D3D12_GPU_DESCRIPTOR_HANDLE t) override {
            CHECK(slot>=1 && slot<=6 && tables[slot]==0 && t.ptr);
            ++binds; tables[slot]=t.ptr;
        }
        void Dispatch(UINT x,UINT y,UINT z) override {
            CHECK(x && y==1 && z==1);
            calls.push_back({pass,family,x,words,tables});
            events.push_back({Op::Dispatch,pass});
        }
    };
    ID3D12Device* active = nullptr;
    std::array<ID3D12RootSignature,2> roots{{{1},{2}}};
    std::array<ID3D12PipelineState,6> psos{{{0},{1},{2},{3},{4},{5}}};
    P::Pass missing = P::Pass::Count;
}

P::NativePass P::Cache::Get(ID3D12Device* device, Pass pass) const noexcept
{
    const auto i=static_cast<unsigned>(pass);
    return device==active && pass!=missing && i>=1 && i<=5 ? NativePass{&roots[i>=4],&psos[i]} : NativePass{};
}
struct P::Cache::State {};
P::Cache::Cache() noexcept = default;
P::Cache::~Cache() = default;

namespace
{
    struct Fixture {
        ID3D12Device device, other;
        ID3D12DescriptorHeap heap;
        std::array<ID3D12Resource, Count> buffers{};
        Recorder list{buffers};
        P::Cache cache;
        C::Outputs candidate{};
        E::PhaseLayout phase{};
        E::Job job{};
        D3D12_GPU_DESCRIPTOR_HANDLE Gpu(unsigned idx) const { return {heap.start.ptr + 32*idx}; }
        explicit Fixture(B::Cells cells, std::uint32_t reserved) {
            active=&device;
            missing=P::Pass::Count;
            heap.device=list.device=&device;
            CHECK(E::Describe(cells,reserved,phase));
            const std::array<UINT64,Count> sizes{{
                phase.samples.bytes,phase.candidates.bytes,phase.candidateOffsets.bytes,phase.triangles.bytes,
                phase.actualWork.bytes,8,phase.actualScan.local.bytes,phase.actualScan.blockTotals.bytes,
                phase.actualScan.blockBases.bytes,phase.actualOffsets.bytes,20,20,8,20}};
            for (std::size_t i=0;i<Count;++i) {
                buffers[i].desc.Width=sizes[i];
                buffers[i].device=&device;
                if (i>=Triangles && i<=ScanStatus) buffers[i].desc.Flags=D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            }
            buffers[Zero].type=D3D12_HEAP_TYPE_UPLOAD;
            buffers[ReserveReadback].type=buffers[ScanReadback].type=D3D12_HEAP_TYPE_READBACK;
            list.states.fill(Common);
            list.states[Zero]=Generic;
            list.states[ReserveReadback]=list.states[ScanReadback]=Dst;
            CHECK(C::Describe(cells,candidate.layout));
            candidate.samples={&buffers[Samples],Srv};
            candidate.candidates={&buffers[Candidates],Srv};
            candidate.offsets={&buffers[CandidateOffsets],Srv};
            candidate.triangleLimit=candidate.layout.layout.maxTriangles;
            const auto blocks=phase.actualScan.blockCount;
            job.completed={&candidate,{8,30},8,30,{0,blocks,reserved,1,blocks}};
            job.budgetBytes=phase.payloadBytes;
            job.heap=&heap;
            job.samples={Gpu(7)};
            job.candidates={Gpu(11)};
            job.candidateOffsets={Gpu(2)};
            job.triangles={{&buffers[Triangles],Common},{Gpu(3)}};
            job.actualWork={{&buffers[Work],Common},{Gpu(4)},{Gpu(12)}};
            job.reservationStatus={{&buffers[ReserveStatus],Common},{Gpu(5)}};
            job.local={{&buffers[Local],Common},{Gpu(6)}};
            job.blockTotals={{&buffers[Totals],Common},{Gpu(8)}};
            job.blockBases={{&buffers[Bases],Common},{Gpu(9)}};
            job.actualOffsets={{&buffers[Offsets],Common},{Gpu(10)}};
            job.scanStatus={{&buffers[ScanStatus],Common},{Gpu(0)}};
            job.zeroUpload=&buffers[Zero];
            job.reservationReadback=&buffers[ReserveReadback];
            job.scanReadback=&buffers[ScanReadback];
        }
        E::Status Record(E::Outputs& out) { return E::Record(&device,&list,cache,job,out); }
    };
    void Verify(B::Cells cells, std::uint32_t reserved, std::uint32_t cg, std::uint32_t sg)
    {
        Fixture f(cells,reserved);
        E::Outputs out;
        CHECK(f.Record(out) == E::Status::Recorded);
        const auto index=[&](std::size_t first,Op op,std::size_t id,State after=Common) {
            for (auto i=first;i<f.list.events.size();++i)
                if (f.list.events[i].op==op && f.list.events[i].id==id &&
                    (op!=Op::Transition || f.list.events[i].after==after)) return i;
            CHECK(false);
            return f.list.events.size();
        };
        CHECK(f.list.calls.size()==5 && f.list.binds==45);
        const std::array<unsigned,5> passes{4,5,1,2,3}, groups{cg,cg,sg,1,sg};
        for (unsigned i=0;i<5;++i) {
            const auto& call=f.list.calls[i];
            CHECK(call.pass==passes[i] && call.groups==groups[i] && call.family==(i<2 ? 2u : 1u));
            const Words w=i<2 ? Words{cells[0],cells[1],cells[2],reserved} :
                               Words{f.phase.layout.cellCount,reserved,0,0};
            const Tables t=i<2 ? Tables{0,f.Gpu(7).ptr,f.Gpu(11).ptr,f.Gpu(2).ptr,f.Gpu(3).ptr,f.Gpu(4).ptr,f.Gpu(5).ptr} :
                                 Tables{0,f.Gpu(12).ptr,f.Gpu(6).ptr,f.Gpu(8).ptr,f.Gpu(9).ptr,f.Gpu(10).ptr,f.Gpu(0).ptr};
            CHECK(call.words==w && call.tables==t);
        }
        const auto validate=index(0,Op::Dispatch,4), emit=index(validate+1,Op::Dispatch,5);
        const auto scan=index(emit+1,Op::Dispatch,1), sums=index(scan+1,Op::Dispatch,2), scatter=index(sums+1,Op::Dispatch,3);
        for (const auto id : {ReserveStatus,ScanStatus}) {
            const auto copy=index(0,Op::Copy,id);
            CHECK(copy<validate);
            CHECK(f.list.events[copy].source==Zero && f.list.events[copy].bytes==(id==ReserveStatus ? 8u : 20u));
        }
        for (const auto id : {Samples,Candidates,CandidateOffsets})
            CHECK(index(0,Op::Transition,id,Srv)<validate);
        CHECK(index(validate+1,Op::Order,ReserveStatus)<emit);
        CHECK(index(emit+1,Op::Transition,Work,Srv)<scan);
        CHECK(index(emit+1,Op::Transition,ScanStatus,Uav)<scan);
        CHECK(index(scan+1,Op::Order,Totals)<sums);
        CHECK(index(scan+1,Op::Order,ScanStatus)<sums);
        CHECK(index(sums+1,Op::Order,Bases)<scatter);
        CHECK(index(sums+1,Op::Order,Local)<scatter);
        CHECK(index(sums+1,Op::Order,ScanStatus)<scatter);
        CHECK(f.list.events[f.list.events.size()-2].id==ReserveReadback);
        CHECK(f.list.events[f.list.events.size()-2].source==ReserveStatus && f.list.events[f.list.events.size()-2].bytes==8);
        CHECK(f.list.events.back().id==ScanReadback && f.list.events.back().source==ScanStatus && f.list.events.back().bytes==20);
        CHECK(out.candidateTotal==reserved && out.layout.layout.cells==cells);
        CHECK(out.actualWork.resource==&f.buffers[Work] && out.actualWork.state==Srv);
        CHECK(out.triangles.resource==&f.buffers[Triangles] && out.triangles.state==Srv);
        CHECK(out.actualOffsets.resource==&f.buffers[Offsets] && out.actualOffsets.state==Srv);
        CHECK(out.candidateOffsets.resource==&f.buffers[CandidateOffsets] && out.candidateOffsets.state==Srv);
        CHECK(out.reservationReadback==&f.buffers[ReserveReadback] && out.scanReadback==&f.buffers[ScanReadback]);
        std::uint32_t packed=100;
        CHECK(F::CheckEmitted({8,31},8,30,cells,{0,f.phase.layout.cellCount},{0,sg,0,1,sg},reserved,packed)==F::Status::Pending);
        CHECK(packed==100);
        CHECK(F::CheckEmitted({8,31},8,31,cells,{0,f.phase.layout.cellCount},{0,sg,0,1,sg},reserved,packed)==F::Status::Empty);
        CHECK(packed==0);
    }

    template<class Fmt> void Reject(E::Status status, Fmt mutate)
    {
        Fixture f({257,1,1},333);
        E::Outputs out;
        out.candidateTotal=98765;
        out.scanReadback=&f.buffers[Samples];
        mutate(f);
        CHECK(f.Record(out)==status);
        CHECK(f.list.events.empty() && f.list.calls.empty() && !f.list.binds);
        CHECK(out.candidateTotal==98765 && out.scanReadback==&f.buffers[Samples]);
    }
}

int main()
{
    Verify({1,1,1},1,1,1);
    Verify({16,16,1},16,4,1);
    Verify({257,1,1},333,5,2);
    Verify({64,64,64},64u*64u*64u*12u,4096,1024);
    using S=E::Status;
    Reject(S::Empty,[](Fixture& f){f.job.completed.scan.total=0; f.job.heap=nullptr;});
    Reject(S::Stale,[](Fixture& f){++f.job.completed.requestedRevision;});
    Reject(S::Pending,[](Fixture& f){--f.job.completed.completedFence;});
    Reject(S::InvalidCandidateProof,[](Fixture& f){++f.job.completed.scan.scatteredBlocks;});
    Reject(S::InvalidCandidateProof,[](Fixture& f){f.job.completed.scan.approved=0;});
    Reject(S::InvalidCandidateProof,[](Fixture& f){f.job.completed.scan.errorFlags=1;});
    Reject(S::BudgetExceeded,[](Fixture& f){f.candidate.triangleLimit=100;});
    Reject(S::InvalidInput,[](Fixture& f){f.job.completed.output=nullptr;});
    Reject(S::InvalidInput,[](Fixture& f){f.device.health=-1;});
    Reject(S::BudgetExceeded,[](Fixture& f){--f.job.budgetBytes;});
    Reject(S::BudgetExceeded,[](Fixture& f){f.job.otherBytes=(std::numeric_limits<std::uint64_t>::max)();});
    Reject(S::PipelineUnavailable,[](Fixture&){missing=P::Pass::ScatterOffsets;});
    Reject(S::PipelineUnavailable,[](Fixture&){missing=P::Pass::EmitMesh;});
    Reject(S::InvalidResource,[](Fixture& f){--f.buffers[Triangles].desc.Width;});
    Reject(S::InvalidResource,[](Fixture& f){f.job.scanReadback=f.job.reservationReadback;});
    Reject(S::InvalidResource,[](Fixture& f){f.job.local.buffer.resource=&f.buffers[Offsets];});
    Reject(S::InvalidResource,[](Fixture& f){f.buffers[ReserveReadback].device=&f.other;});
    Reject(S::InvalidTable,[](Fixture& f){f.job.actualWork.scan.gpu=f.job.actualWork.emit.gpu;});
    Reject(S::InvalidTable,[](Fixture& f){++f.job.actualWork.scan.gpu.ptr;});
    E::PhaseLayout layout;
    CHECK(E::Describe({1,1,1},1,layout) && layout.payloadBytes==192);
    CHECK(!E::Describe({1,1,1},0,layout) && layout.payloadBytes==192);
    Fixture f({1,8,3},48);
    f.job.otherBytes=0x100000000ull;
    f.job.budgetBytes+=f.job.otherBytes;
    E::Outputs out;
    CHECK(f.Record(out)==S::Recorded && out.candidateTotal==48);
    std::cout << "Field Mesh GPU emit and actual scan recording: PASS (" << checks << " checks)\n";
}
