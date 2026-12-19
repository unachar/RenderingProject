// CPU-only recording test; no D3D12 SDK, GPU, command queue or fence.
// c++ -std=c++17 -Isource -Itools/test_support/field_mesh_d3d12 -Wall -Wextra -Werror -pedantic tools/test_field_mesh_gpu_classify.cpp -o /tmp/test_field_mesh_gpu_classify
#include "rendering/field/fieldmeshgpuclassify.h"
#include "rendering/field/fieldmeshdispatch.h"

#include <array>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <type_traits>
#include <vector>

namespace Core = UnifiedField::FieldMeshGpuClassify;
namespace Pipes = UnifiedField::FieldMeshGpuPipeline;
namespace Budget = UnifiedField::FieldMeshBudget;
namespace Proof = UnifiedField::FieldMeshDispatch;

using Handle = D3D12_GPU_DESCRIPTOR_HANDLE;
using St = D3D12_RESOURCE_STATES;
using Value = std::uint32_t;
static_assert(!std::is_same_v<Core::StructuredSrv, Core::StructuredUav>);
static_assert(!std::is_same_v<Core::RawUav, Core::StructuredUav>);

namespace
{
    unsigned checks = 0;
#define CHECK(expr) do { ++checks; if (!(expr)) { std::cerr << __LINE__ << " failed: " << #expr << '\n'; std::exit(1); } } while(false)
    constexpr St Common = D3D12_RESOURCE_STATE_COMMON;
    constexpr St Srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    constexpr St Uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    constexpr St CopyDest = D3D12_RESOURCE_STATE_COPY_DEST;
    constexpr St CopySource = D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr St GenericRead = D3D12_RESOURCE_STATE_GENERIC_READ;
    enum Resource : std::size_t { Samples, Work, Local, Totals, Bases, Offsets, Status, Zeros, Readback, Count };
    enum class Op { Transition, UavOrder, Copy, Dispatch };
    struct Event {
        Op op;
        std::size_t resource = 0, source = 0;
        UINT64 bytes = 0;
        St before = Common, after = Common;
    };
    using Constants = std::array<Value, 4>;
    using Tables = std::array<UINT64, 7>;
    struct Call { unsigned pass, family, x; Constants constants; Tables tables; };
    struct Recorder final : ID3D12GraphicsCommandList {
        std::array<ID3D12Resource, Count>& buffer;
        std::array<St, Count> states{};
        std::vector<Event> events;
        std::vector<Call> calls;
        unsigned roots = 0, pipelines = 0, constantsBound = 0, tablesBound = 0;
        unsigned family = 0, pass = 0;
        Constants words{};
        Tables tables{};
        explicit Recorder(std::array<ID3D12Resource, Count>& b) : buffer(b) {}
        bool Untouched() const { return events.empty() && calls.empty() && !roots && !pipelines && !constantsBound && !tablesBound; }
        std::size_t Index(ID3D12Resource* res) {
            for (std::size_t i = 0; i < Count; ++i)
                if (res == &buffer[i]) return i;
            CHECK(false);
            return 0;
        }
        void ResourceBarrier(UINT n, const D3D12_RESOURCE_BARRIER* b) override {
            CHECK(n > 0);
            for (UINT i=0; i<n; ++i) {
                CHECK(b[i].Flags == D3D12_RESOURCE_BARRIER_FLAG_NONE);
                if (b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
                    const auto& t = b[i].Transition;
                    const auto id = Index(t.pResource);
                    CHECK(t.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES);
                    CHECK(states[id] == t.StateBefore && t.StateBefore != t.StateAfter);
                    CHECK(id != Zeros && id != Readback);
                    states[id] = t.StateAfter;
                    events.push_back({Op::Transition, id, 0, 0, t.StateBefore, t.StateAfter});
                } else {
                    CHECK(b[i].Type == D3D12_RESOURCE_BARRIER_TYPE_UAV);
                    const auto id = Index(b[i].UAV.pResource);
                    CHECK(states[id] == Uav);
                    events.push_back({Op::UavOrder, id});
                }
            }
        }
        void CopyBufferRegion(ID3D12Resource* dst, UINT64 dstOff, ID3D12Resource* src, UINT64 srcOff, UINT64 n) override {
            const auto d = Index(dst), s = Index(src);
            CHECK(dstOff == 0 && srcOff == 0);
            CHECK(states[d] == CopyDest && (states[s] == CopySource || states[s] == GenericRead));
            events.push_back({Op::Copy, d, s, n});
        }
        void SetComputeRootSignature(ID3D12RootSignature* root) override {
            CHECK(root);
            ++roots;
            family = root->family;
            words = {};
            tables = {};
        }
        void SetPipelineState(ID3D12PipelineState* pso) override {
            CHECK(pso);
            ++pipelines;
            pass = pso->pass;
        }
        void SetComputeRoot32BitConstants(UINT slot, UINT count, const void* values, UINT offset) override {
            CHECK(slot == 0 && count == 4 && offset == 0);
            ++constantsBound;
            const auto* p = static_cast<const Value*>(values);
            for (std::size_t i = 0; i < words.size(); ++i) words[i] = p[i];
        }
        void SetComputeRootDescriptorTable(UINT slot, Handle gpu) override {
            CHECK(slot >= 1 && slot <= 6 && tables[slot] == 0 && gpu.ptr);
            ++tablesBound;
            tables[slot] = gpu.ptr;
        }
        void Dispatch(UINT x, UINT y, UINT z) override {
            CHECK(x > 0 && y == 1 && z == 1);
            calls.push_back({pass, family, x, words, tables});
            events.push_back({Op::Dispatch, pass});
        }
    };
    ID3D12Device* activeDevice = nullptr;
    ID3D12RootSignature classifyRoot{0}, scanRoot{1};
    std::array<ID3D12PipelineState,4> psos{{{0},{1},{2},{3}}};
    Pipes::Pass missingPass = Pipes::Pass::Count;
}

Pipes::NativePass Pipes::Cache::Get(ID3D12Device* device, Pass pass) const noexcept
{
    const auto index = static_cast<unsigned>(pass);
    return device == activeDevice && pass != missingPass && index < psos.size() ?
          NativePass{index ? &scanRoot : &classifyRoot, &psos[index]} : NativePass{};
}
struct Pipes::Cache::State {};
Pipes::Cache::Cache() noexcept = default;
Pipes::Cache::~Cache() = default;

namespace
{
    struct Fixture {
        ID3D12Device device, otherDevice;
        ID3D12DescriptorHeap heap;
        std::array<ID3D12Resource, Count> buffer{};
        Recorder list{buffer};
        Pipes::Cache cache;
        Core::Job job{};
        Core::PhaseLayout layout{};
        Handle Gpu(unsigned i) const { return {heap.start.ptr + 32 * i}; }
        explicit Fixture(Budget::Cells cells) {
            activeDevice = &device;
            missingPass = Pipes::Pass::Count;
            list.device = heap.device = &device;
            CHECK(Core::Describe(cells, layout));
            const std::array<UINT64, Count> widths{{layout.samples.bytes, layout.candidates.bytes,
                layout.scan.local.bytes, layout.scan.blockTotals.bytes, layout.scan.blockBases.bytes,
                layout.offsets.bytes, 20, 20, 20}};
            for (std::size_t i=0; i<Count; ++i) {
                buffer[i].device = &device;
                buffer[i].desc.Width = widths[i];
                if (i >= Work && i <= Status)
                    buffer[i].desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
            }
            buffer[Zeros].type = D3D12_HEAP_TYPE_UPLOAD;
            buffer[Readback].type = D3D12_HEAP_TYPE_READBACK;
            job.cells = cells;
            job.triangleLimit = layout.layout.maxTriangles;
            job.budgetBytes = layout.payloadBytes;
            job.heap = &heap;
            job.samples = {{&buffer[Samples], CopyDest}, {Gpu(5)}};
            job.candidates = {{&buffer[Work], Common}, {Gpu(11)}, {Gpu(2)}};
            job.local = {{&buffer[Local], Common}, {Gpu(7)}};
            job.blockTotals = {{&buffer[Totals], Common}, {Gpu(4)}};
            job.blockBases = {{&buffer[Bases], Common}, {Gpu(8)}};
            job.offsets = {{&buffer[Offsets], Common}, {Gpu(9)}};
            job.status = {{&buffer[Status], Common}, {Gpu(12)}};
            job.zeroUpload = &buffer[Zeros];
            job.statusReadback = &buffer[Readback];
            list.states.fill(Common);
            list.states[Samples] = CopyDest;
            list.states[Zeros] = GenericRead;
            list.states[Readback] = CopyDest;
        }
        Core::Status Record(Core::Outputs& out) { return Core::Record(&device, &list, cache, job, out); }
    };

    void Verify(Budget::Cells cells, UINT groups, unsigned blocks, bool reuseUav)
    {
        Fixture f(cells);
        if (reuseUav) {
            f.job.candidates.buffer.state = f.list.states[Work] = Uav;
            f.job.local.buffer.state = f.list.states[Local] = Uav;
            f.job.status.buffer.state = f.list.states[Status] = CopySource;
        }
        Core::Outputs out;
        CHECK(f.Record(out) == Core::Status::Recorded);
        CHECK(f.list.calls.size() == 4 && f.list.roots == 4 && f.list.pipelines == 4);
        CHECK(f.list.constantsBound == 4 && f.list.tablesBound == 20);
        CHECK((f.list.calls[0].constants == Constants{cells[0],cells[1],cells[2],0}));
        CHECK((f.list.calls[0].tables == Tables{0,f.Gpu(5).ptr,f.Gpu(11).ptr,0,0,0,0}));
        const std::array<UINT,4> wanted{groups,blocks,1,blocks};
        for (unsigned i=0;i<4;++i) {
            CHECK(f.list.calls[i].x == wanted[i] && f.list.calls[i].pass == i);
            CHECK(f.list.calls[i].family == (i ? 1u : 0u));
            if (!i) continue;
            CHECK((f.list.calls[i].constants == Constants{f.layout.layout.cellCount, f.job.triangleLimit, 0, 0}));
            CHECK((f.list.calls[i].tables == Tables{0,f.Gpu(2).ptr,f.Gpu(7).ptr,f.Gpu(4).ptr,
                                                   f.Gpu(8).ptr,f.Gpu(9).ptr,f.Gpu(12).ptr}));
        }
        auto checkpoint = [&](std::size_t begin, Op op, std::size_t id, St after=Common) {
            auto it = begin;
            for (; it < f.list.events.size(); ++it)
                if (f.list.events[it].op == op && f.list.events[it].resource == id &&
                    (op != Op::Transition || f.list.events[it].after == after)) return it;
            CHECK(false);
            return it;
        };
        const auto clear = checkpoint(0, Op::Copy, Status);
        const auto classify = checkpoint(0, Op::Dispatch, 0);
        const auto scan = checkpoint(classify+1, Op::Dispatch, 1);
        const auto sums = checkpoint(scan+1, Op::Dispatch, 2);
        const auto scatter = checkpoint(sums+1, Op::Dispatch, 3);
        CHECK(clear < classify);
        CHECK(f.list.events[clear].source == Zeros && f.list.events[clear].bytes == 20);
        CHECK(checkpoint(0, Op::Transition, Samples, Srv) < classify);
        CHECK(checkpoint(0, reuseUav ? Op::UavOrder : Op::Transition, Work, Uav) < classify);
        CHECK(checkpoint(classify+1, Op::Transition, Work, Srv) < scan);
        CHECK(checkpoint(clear+1, Op::Transition, Status, Uav) < scan);
        CHECK(checkpoint(classify+1, reuseUav ? Op::UavOrder : Op::Transition, Local, Uav) < scan);
        CHECK(checkpoint(scan+1, Op::UavOrder, Totals) < sums);
        CHECK(checkpoint(scan+1, Op::UavOrder, Status) < sums);
        CHECK(checkpoint(sums+1, Op::UavOrder, Bases) < scatter);
        CHECK(checkpoint(sums+1, Op::UavOrder, Local) < scatter);
        CHECK(checkpoint(sums+1, Op::UavOrder, Status) < scatter);
        CHECK(checkpoint(scatter+1, Op::Transition, Status, CopySource) < f.list.events.size()-1);
        CHECK(checkpoint(scatter+1, Op::Transition, Offsets, Srv) < f.list.events.size()-1);
        CHECK(checkpoint(scatter+1, Op::Copy, Readback) == f.list.events.size()-1);
        CHECK(f.list.events.back().source == Status && f.list.events.back().bytes == 20);
        CHECK(out.layout.layout.cells == cells && out.triangleLimit == f.job.triangleLimit);
        CHECK(out.samples.resource == &f.buffer[Samples] && out.samples.state == Srv);
        CHECK(out.candidates.resource == &f.buffer[Work] && out.candidates.state == Srv);
        CHECK(out.offsets.resource == &f.buffer[Offsets] && out.offsets.state == Srv);
        CHECK(out.local.resource == &f.buffer[Local] && out.local.state == Uav);
        CHECK(out.blockTotals.resource == &f.buffer[Totals] && out.blockTotals.state == Uav);
        CHECK(out.blockBases.resource == &f.buffer[Bases] && out.blockBases.state == Uav);
        CHECK(out.status.resource == &f.buffer[Status] && out.status.state == CopySource);
        CHECK(out.statusReadback == &f.buffer[Readback]);
        std::uint32_t reserved = 123;
        const Budget::ScanStatusRecord emptyProof{0,blocks,0,1,blocks};
        CHECK(Proof::CheckCandidates({1,2},1,1,cells,emptyProof,out.triangleLimit,reserved) == Proof::Status::Pending);
        CHECK(reserved == 123);
        CHECK(Proof::CheckCandidates({1,2},1,2,cells,emptyProof,out.triangleLimit,reserved) == Proof::Status::Empty);
        CHECK(reserved == 0);
    }

    template<class Mutator> void Reject(Core::Status expected, Mutator mutate)
    {
        Fixture f({5,7,9});
        Core::Outputs out;
        out.triangleLimit = 1234567;
        out.statusReadback = &f.buffer[Samples];
        mutate(f);
        CHECK(f.Record(out) == expected);
        CHECK(f.list.Untouched() && out.triangleLimit == 1234567 && out.statusReadback == &f.buffer[Samples]);
    }
}

int main()
{
    Verify({1,1,1},1,1,false);
    Verify({16,16,1},4,1,true);
    Verify({257,1,1},5,2,false);
    Verify({64,64,64},4096,1024,true);
    Core::PhaseLayout layout;
    CHECK(Core::Describe({1,1,1},layout) && layout.payloadBytes == 116);
    layout.payloadBytes = 234;
    CHECK(!Core::Describe({0,1,1},layout) && layout.payloadBytes == 234);
    CHECK(!Core::Describe({65,64,64},layout) && layout.payloadBytes == 234);
    using S = Core::Status;
    Reject(S::InvalidInput, [](Fixture& f){ f.job.cells = {0,1,1}; });
    Reject(S::InvalidInput, [](Fixture& f){ ++f.job.triangleLimit; });
    Reject(S::InvalidInput, [](Fixture& f){ f.device.health = -1; });
    Reject(S::InvalidInput, [](Fixture& f){ f.list.type = D3D12_COMMAND_LIST_TYPE_COMPUTE; });
    Reject(S::InvalidInput, [](Fixture& f){ f.list.device = &f.otherDevice; });
    Reject(S::BudgetExceeded, [](Fixture& f){ --f.job.budgetBytes; });
    Reject(S::BudgetExceeded, [](Fixture& f){ f.job.otherBytes = (std::numeric_limits<std::uint64_t>::max)(); });
    Reject(S::PipelineUnavailable, [](Fixture&){ missingPass = Pipes::Pass::ScatterOffsets; });
    Reject(S::InvalidTable, [](Fixture& f){ f.heap.desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER; });
    Reject(S::InvalidTable, [](Fixture& f){ f.heap.desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE; });
    Reject(S::InvalidTable, [](Fixture& f){ f.heap.device = &f.otherDevice; });
    Reject(S::InvalidTable, [](Fixture& f){ f.job.offsets.table.gpu = f.Gpu(16); });
    Reject(S::InvalidTable, [](Fixture& f){ ++f.job.offsets.table.gpu.ptr; });
    Reject(S::InvalidTable, [](Fixture& f){ f.job.offsets.table.gpu = f.job.local.table.gpu; });
    Reject(S::InvalidTable, [](Fixture& f){ f.job.offsets.table.gpu = {}; });
    Reject(S::InvalidTable, [](Fixture& f){ f.device.increment = 0; });
    Reject(S::InvalidTable, [](Fixture& f){ f.heap.start.ptr = 0; });
    Reject(S::InvalidResource, [](Fixture& f){ f.job.local.buffer.resource = nullptr; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Local].device = &f.otherDevice; });
    Reject(S::InvalidResource, [](Fixture& f){ f.job.local.buffer.resource = &f.buffer[Offsets]; });
    Reject(S::InvalidResource, [](Fixture& f){ --f.buffer[Status].desc.Width; });
    Reject(S::InvalidResource, [](Fixture& f){ ++f.buffer[Status].desc.Width; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Samples].desc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Offsets].desc.Flags = D3D12_RESOURCE_FLAG_NONE; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Samples].desc.Flags = D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE; });
    Reject(S::InvalidResource, [](Fixture& f){ f.job.statusReadback = &f.buffer[Zeros]; });
    Reject(S::InvalidResource, [](Fixture& f){ f.job.samples.buffer.state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Zeros].type = D3D12_HEAP_TYPE_READBACK; });
    Reject(S::InvalidResource, [](Fixture& f){ f.buffer[Readback].heapFailure = true; });
    Fixture zero({1,1,1});
    zero.job.triangleLimit = 0;
    zero.job.otherBytes = 0x100000000ull;
    zero.job.budgetBytes += zero.job.otherBytes;
    Core::Outputs out;
    CHECK(zero.Record(out) == S::Recorded && zero.list.calls[1].constants[1] == 0);
    std::cout << "Field Mesh GPU classify recording: PASS (" << checks << " checks)\n";
}
