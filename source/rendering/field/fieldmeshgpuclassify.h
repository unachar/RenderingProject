#pragma once

#include "fieldmeshdispatch.h"
#include "fieldmeshgpupipeline.h"

#include <d3d12.h>
#include <array>
#include <cstdint>
#include <limits>

namespace UnifiedField::FieldMeshGpuClassify
{
    // One private recording phase of a bounded, uniform field mesh job.
    // No command list, heap, resource, queue, PSO, fence or descriptor lease is owned here.
    namespace Budget = FieldMeshBudget;
    namespace Pipeline = FieldMeshGpuPipeline;

    template<Pipeline::ViewKind Kind>
    struct Table
    {
        D3D12_GPU_DESCRIPTOR_HANDLE gpu{};
    };

    using StructuredSrv = Table<Pipeline::ViewKind::StructuredSrv>;
    using StructuredUav = Table<Pipeline::ViewKind::StructuredUav>;
    using RawUav = Table<Pipeline::ViewKind::RawUav>;

    struct BufferState
    {
        ID3D12Resource* resource = nullptr;
        D3D12_RESOURCE_STATES state = D3D12_RESOURCE_STATE_COMMON;
    };

    struct PhaseLayout
    {
        Budget::Layout layout{};
        Budget::Buffer samples{}, candidates{}, offsets{};
        Budget::ScanStorage scan{};
        // This includes the GPU scan status, a dedicated zero upload and status
        // readback. These are payloads, not allocation info or measured VRAM.
        std::uint64_t payloadBytes = 0;
    };

    [[nodiscard]] inline bool Describe(Budget::Cells cells, PhaseLayout& out) noexcept
    {
        Budget::PipelineAllocation source;
        if (Budget::PlanPipeline(cells, 0, 0, (std::numeric_limits<std::uint64_t>::max)(), {}, source) !=
            Budget::Status::Ok)
            return false;
        const auto& base = source.base;
        const auto& scan = source.candidateScan;
        // All terms are bounded by the validated lattice dimensions and ABI.
        out = {base.layout, base.samples, base.candidates, base.offsets, scan,
               base.samples.bytes + base.candidates.bytes + base.offsets.bytes + scan.local.bytes +
               scan.blockTotals.bytes + scan.blockBases.bytes + scan.status.bytes * 3};
        return true;
    }

    struct Job
    {
        Budget::Cells cells{};
        std::uint32_t triangleLimit = 0; // Zero is legal: prove an empty field or reject nonempty candidates.
        std::uint64_t budgetBytes = 0;
        // All other peak charges: physical alloc rounding/placement,
        // resident/retired objects, descriptors, mesh and sample staging, etc.
        std::uint64_t otherBytes = 0;
        ID3D12DescriptorHeap* heap = nullptr;
        struct { BufferState buffer{}; StructuredSrv table{}; } samples{};
        struct { BufferState buffer{}; StructuredUav classify{}; StructuredSrv scan{}; } candidates{};
        struct { BufferState buffer{}; StructuredUav table{}; } local{}, blockTotals{}, blockBases{}, offsets{};
        struct { BufferState buffer{}; RawUav table{}; } status{};
        ID3D12Resource* zeroUpload = nullptr;
        ID3D12Resource* statusReadback = nullptr;
        ID3D12Resource* sampleUpload = nullptr; // Optional immutable exact-width float lattice.
    };

    struct Outputs
    {
        PhaseLayout layout{};
        std::uint32_t triangleLimit = 0;
        BufferState samples{}, candidates{}, offsets{}, local{}, blockTotals{}, blockBases{}, status{};
        ID3D12Resource* statusReadback = nullptr;
    };

    enum class Status { Recorded, InvalidInput, BudgetExceeded, PipelineUnavailable, InvalidResource, InvalidTable };

    namespace Detail
    {
        inline constexpr auto Srv = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
        inline constexpr auto Uav = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
        inline constexpr auto CopyDst = D3D12_RESOURCE_STATE_COPY_DEST;
        inline constexpr auto CopySrc = D3D12_RESOURCE_STATE_COPY_SOURCE;
        inline constexpr std::array<Pipeline::Pass, 4> Passes{{Pipeline::Pass::Classify, Pipeline::Pass::ScanCells,
            Pipeline::Pass::ScanBlockSums, Pipeline::Pass::ScatterOffsets}};

        inline bool SameDevice(ID3D12DeviceChild* object, ID3D12Device* device) noexcept
        {
            if (!object)
                return false;
            ID3D12Device* owner = nullptr;
            const auto result = object->GetDevice(IID_PPV_ARGS(&owner));
            const bool same = !FAILED(result) && owner == device;
            if (owner)
                owner->Release();
            return same;
        }

        inline bool KnownDefaultState(D3D12_RESOURCE_STATES state) noexcept
        {
            return state == D3D12_RESOURCE_STATE_COMMON || state == Srv || state == Uav ||
                   state == CopyDst || state == CopySrc;
        }

        struct Requirement
        {
            BufferState buffer{};
            std::uint64_t bytes = 0;
            D3D12_HEAP_TYPE heap = D3D12_HEAP_TYPE_DEFAULT;
            bool srv = false;
            bool uav = false;
        };

        inline bool CheckResource(ID3D12Device* device, const Requirement& r) noexcept
        {
            if (!SameDevice(r.buffer.resource, device))
                return false;
            const auto desc = r.buffer.resource->GetDesc();
            if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER || desc.Width != r.bytes ||
                ((r.srv || r.buffer.state == Srv) && (desc.Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE)) ||
                ((r.uav || r.buffer.state == Uav) && !(desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS)) ||
                (r.heap == D3D12_HEAP_TYPE_DEFAULT && !KnownDefaultState(r.buffer.state)))
                return false;
            D3D12_HEAP_PROPERTIES heap{};
            return !FAILED(r.buffer.resource->GetHeapProperties(&heap, nullptr)) && heap.Type == r.heap;
        }

        template<std::size_t N>
        bool CheckResources(ID3D12Device* device, const std::array<Requirement, N>& resources) noexcept
        {
            for (std::size_t i = 0; i < N; ++i)
            {
                if (!CheckResource(device, resources[i]))
                    return false;
                for (std::size_t j = 0; j < i; ++j)
                    if (resources[j].buffer.resource == resources[i].buffer.resource)
                        return false;
            }
            return true;
        }

        template<std::size_t N>
        bool CheckTables(ID3D12Device* device, ID3D12DescriptorHeap* heap,
                         const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, N>& views) noexcept
        {
            if (!SameDevice(heap, device))
                return false;
            const auto desc = heap->GetDesc();
            if (desc.Type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV ||
                !(desc.Flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE))
                return false;
            const auto first = heap->GetGPUDescriptorHandleForHeapStart().ptr;
            const auto stride = device->GetDescriptorHandleIncrementSize(desc.Type);
            if (!first || !stride)
                return false;
            for (std::size_t i = 0; i < N; ++i)
            {
                const auto ptr = views[i].ptr;
                if (ptr < first || (ptr - first) % stride || (ptr - first) / stride >= desc.NumDescriptors)
                    return false;
                for (std::size_t j = 0; j < i; ++j)
                    if (views[j].ptr == ptr)
                        return false;
            }
            return true;
        }

        constexpr auto Classify = Pipeline::Describe(Pipeline::Family::Classify);
        constexpr auto Scan = Pipeline::Describe(Pipeline::Family::Scan);
        static_assert(Classify->viewCount == 2 && Scan->viewCount == 6);
        static_assert(Classify->views[0].kind == Pipeline::ViewKind::StructuredSrv &&
                      Classify->views[1].kind == Pipeline::ViewKind::StructuredUav);
        static_assert(Scan->views[0].kind == Pipeline::ViewKind::StructuredSrv &&
                      Scan->views[1].kind == Pipeline::ViewKind::StructuredUav &&
                      Scan->views[2].kind == Pipeline::ViewKind::StructuredUav &&
                      Scan->views[3].kind == Pipeline::ViewKind::StructuredUav &&
                      Scan->views[4].kind == Pipeline::ViewKind::StructuredUav &&
                      Scan->views[5].kind == Pipeline::ViewKind::RawUav);

        inline D3D12_RESOURCE_BARRIER UavBarrier(ID3D12Resource* buffer) noexcept
        {
            D3D12_RESOURCE_BARRIER b{};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
            b.UAV.pResource = buffer;
            return b;
        }

        template<std::size_t N>
        struct Barriers
        {
            std::array<D3D12_RESOURCE_BARRIER, N> items{};
            UINT count = 0;

            void To(BufferState from, D3D12_RESOURCE_STATES target) noexcept
            {
                if (from.state != target)
                {
                    auto& b = items[count++];
                    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                    b.Transition = {from.resource, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, from.state, target};
                }
                else if (target == Uav)
                {
                    // The preceding user of a reused UAV may have written it.
                    items[count++] = UavBarrier(from.resource);
                }
            }

            void Emit(ID3D12GraphicsCommandList* list) const noexcept
            {
                if (count)
                    list->ResourceBarrier(count, items.data());
            }
        };

        template<std::size_t N>
        void DispatchFieldPass(ID3D12GraphicsCommandList* list, Pipeline::NativePass pass,
                      const Pipeline::FamilyDescription& family,
                      const std::array<std::uint32_t, Pipeline::ConstantsDwords>& constants,
                      const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, N>& views, std::uint32_t groups) noexcept
        {
            list->SetComputeRootSignature(pass.root);
            list->SetPipelineState(pass.pso);
            list->SetComputeRoot32BitConstants(Pipeline::ConstantsRootSlot, Pipeline::ConstantsDwords,
                                               constants.data(), 0);
            for (std::size_t i = 0; i < N; ++i)
                list->SetComputeRootDescriptorTable(family.views[i].rootSlot, views[i]);
            list->Dispatch(groups, 1, 1);
        }
        struct ScanRecording
        {
            BufferState work, status, local, totals, bases, offsets;
            std::uint32_t cells, triangleLimit, blocks;
            std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 6> views;
        };

        // Reuse the actual shader order and state edges for both prefix scans.
        // The caller must zero the status and validate every input before recording.
        inline void RecordScan(ID3D12GraphicsCommandList* list, const Pipeline::NativePass* native,
                               const ScanRecording& scan) noexcept
        {
            Barriers<6> begin;
            begin.To(scan.work, Srv);
            begin.To(scan.status, Uav);
            begin.To(scan.local, Uav);
            begin.To(scan.totals, Uav);
            begin.To(scan.bases, Uav);
            begin.To(scan.offsets, Uav);
            begin.Emit(list);
            const std::array<std::uint32_t, Pipeline::ConstantsDwords> constants{
                scan.cells, scan.triangleLimit, 0, 0};
            DispatchFieldPass(list, native[0], *Scan, constants, scan.views, scan.blocks);

            const std::array<D3D12_RESOURCE_BARRIER, 2> beforeSums{{
                UavBarrier(scan.totals.resource), UavBarrier(scan.status.resource)}};
            list->ResourceBarrier(static_cast<UINT>(beforeSums.size()), beforeSums.data());
            DispatchFieldPass(list, native[1], *Scan, constants, scan.views, 1);

            const std::array<D3D12_RESOURCE_BARRIER, 3> beforeScatter{{
                UavBarrier(scan.bases.resource), UavBarrier(scan.local.resource), UavBarrier(scan.status.resource)}};
            list->ResourceBarrier(static_cast<UINT>(beforeScatter.size()), beforeScatter.data());
            DispatchFieldPass(list, native[2], *Scan, constants, scan.views, scan.blocks);
        }
    }

    // Record into the caller's OPEN direct graphics command list. Its globally
    // shared CBV/SRV/UAV heap must already be bound. Do not change any heap:
    // this preserves previously bound graphics/sampler heaps. Compute
    // root/PSO state is touched; the next compute user must bind its own.
    //
    // All nine resources (ten with sampleUpload) must be distinct, physically nonaliasing buffers from
    // this device and remain live through the actual submission fence, as must
    // descriptors and PSOs. Default resource states are command-list states.
    // Explicitly account for legacy buffer decay to COMMON between separate
    // ExecuteCommandLists submissions; Outputs states apply at record end
    // inside this submission, not as a post-fence global state tracker.
    // UPLOAD is always GENERIC_READ; first 20 bytes must be initialized to
    // zero and immutable. READBACK is always COPY_DEST. Neither is mapped here.
    // An optional GENERIC_READ sampleUpload holds the finite X-fastest float
    // lattice. Its copy also occurs only after the entire job passes preflight.
    // All views are leased by caller in heap, start at element/byte zero,
    // and use exactly Describe's strides/counts (raw status: 5 DWORDs,
    // typeless R32 + RAW flag, no UAV counters). D3D12 cannot inspect populated
    // descriptor contents or the externally bound heap via command-list API.
    //
    // Invalid inputs leave the list and Outputs untouched. Recorded is NOT a
    // valid mesh or candidate proof. After the actual graphics fence completes
    // on a healthy device, use FieldMeshDispatch::CheckCandidates with this
    // job's own revision and 20-byte readback. Only that proof authorizes Emit;
    // zero triangles skips Emit. Fail/stale jobs do not publish anything.
    [[nodiscard]] inline Status Record(ID3D12Device* device, ID3D12GraphicsCommandList* list,
                                       const Pipeline::Cache& cache, const Job& job, Outputs& out) noexcept
    {
        using namespace Detail;
        PhaseLayout phase;
        if (!device || !list || FAILED(device->GetDeviceRemovedReason()) ||
            list->GetType() != D3D12_COMMAND_LIST_TYPE_DIRECT || !SameDevice(list, device) ||
            !Describe(job.cells, phase) || job.triangleLimit > phase.layout.maxTriangles)
            return Status::InvalidInput;
        const auto payload = phase.payloadBytes + (job.sampleUpload ? phase.samples.bytes : 0);
        if (job.otherBytes > job.budgetBytes || payload > job.budgetBytes - job.otherBytes)
            return Status::BudgetExceeded;

        std::array<Pipeline::NativePass, Passes.size()> native{};
        for (std::size_t i = 0; i < Passes.size(); ++i)
        {
            native[i] = cache.Get(device, Passes[i]);
            if (!native[i])
                return Status::PipelineUnavailable;
        }

        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 2> classify{{job.samples.table.gpu, job.candidates.classify.gpu}};
        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 6> scan{{
            job.candidates.scan.gpu, job.local.table.gpu, job.blockTotals.table.gpu,
            job.blockBases.table.gpu, job.offsets.table.gpu, job.status.table.gpu}};
        const std::array<D3D12_GPU_DESCRIPTOR_HANDLE, 8> allViews{{
            classify[0], classify[1], scan[0], scan[1], scan[2], scan[3], scan[4], scan[5]}};
        if (!CheckTables(device, job.heap, allViews))
            return Status::InvalidTable;

        constexpr std::uint64_t statusBytes = sizeof(Budget::ScanStatusRecord);
        const std::array<Requirement, 9> resources{{
            {job.samples.buffer, phase.samples.bytes, D3D12_HEAP_TYPE_DEFAULT, true},
            {job.candidates.buffer, phase.candidates.bytes, D3D12_HEAP_TYPE_DEFAULT, true, true},
            {job.local.buffer, phase.scan.local.bytes, D3D12_HEAP_TYPE_DEFAULT, false, true},
            {job.blockTotals.buffer, phase.scan.blockTotals.bytes, D3D12_HEAP_TYPE_DEFAULT, false, true},
            {job.blockBases.buffer, phase.scan.blockBases.bytes, D3D12_HEAP_TYPE_DEFAULT, false, true},
            {job.offsets.buffer, phase.offsets.bytes, D3D12_HEAP_TYPE_DEFAULT, true, true},
            {job.status.buffer, statusBytes, D3D12_HEAP_TYPE_DEFAULT, false, true},
            {{job.zeroUpload, D3D12_RESOURCE_STATE_GENERIC_READ}, statusBytes, D3D12_HEAP_TYPE_UPLOAD},
            {{job.statusReadback, CopyDst}, statusBytes, D3D12_HEAP_TYPE_READBACK}}};
        if (!CheckResources(device, resources))
            return Status::InvalidResource;
        if (job.sampleUpload)
        {
            if (!CheckResource(device, {{job.sampleUpload, D3D12_RESOURCE_STATE_GENERIC_READ},
                                        phase.samples.bytes, D3D12_HEAP_TYPE_UPLOAD}))
                return Status::InvalidResource;
            for (const auto& resource : resources)
                if (resource.buffer.resource == job.sampleUpload)
                    return Status::InvalidResource;
        }

        Barriers<3> start;
        start.To(job.status.buffer, CopyDst);
        start.To(job.samples.buffer, job.sampleUpload ? CopyDst : Srv);
        start.To(job.candidates.buffer, Uav);
        start.Emit(list);
        if (job.sampleUpload)
        {
            const auto samples = job.samples.buffer.resource;
            list->CopyBufferRegion(samples, 0, job.sampleUpload, 0, phase.samples.bytes);
            Barriers<1> uploaded;
            uploaded.To({samples, CopyDst}, Srv);
            uploaded.Emit(list);
        }
        list->CopyBufferRegion(job.status.buffer.resource, 0, job.zeroUpload, 0, statusBytes);
        const std::array<std::uint32_t, Pipeline::ConstantsDwords> classifyConstants{
            job.cells[0], job.cells[1], job.cells[2], 0};
        DispatchFieldPass(list, native[0], *Classify, classifyConstants, classify, phase.layout.dispatchGroupsX);

        RecordScan(list, native.data() + 1, {{job.candidates.buffer.resource, Uav}, {job.status.buffer.resource, CopyDst},
            job.local.buffer, job.blockTotals.buffer, job.blockBases.buffer, job.offsets.buffer,
            phase.layout.cellCount, job.triangleLimit, phase.scan.blockCount, scan});

        Barriers<2> finish;
        finish.To({job.status.buffer.resource, Uav}, CopySrc);
        finish.To({job.offsets.buffer.resource, Uav}, Srv);
        finish.Emit(list);
        list->CopyBufferRegion(job.statusReadback, 0, job.status.buffer.resource, 0, statusBytes);

        out = {phase, job.triangleLimit, {job.samples.buffer.resource, Srv}, {job.candidates.buffer.resource, Srv},
                {job.offsets.buffer.resource, Srv}, {job.local.buffer.resource, Uav}, {job.blockTotals.buffer.resource, Uav},
                {job.blockBases.buffer.resource, Uav}, {job.status.buffer.resource, CopySrc}, job.statusReadback};
        return Status::Recorded;
    }
}
