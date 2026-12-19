#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace UnifiedField::FieldMeshBudget
{
    // ABI of UnifiedFieldMeshClassifyCS.hlsl and UnifiedFieldMeshEmitCS.hlsl.
    // This is CPU accounting and an offset reference, not a GPU scan or a
    // DX12 allocation query. Keep the record layouts and limits in sync.
    inline constexpr std::uint32_t MaxCells = 64u * 64u * 64u;
    inline constexpr std::uint32_t MaxTrianglesPerCell = 12;
    inline constexpr std::uint32_t ThreadsPerGroup = 64;
    static_assert(MaxCells <= (std::numeric_limits<std::uint32_t>::max)() / MaxTrianglesPerCell);

    using Cells = std::array<std::uint32_t, 3>;

    struct WorkRecord
    {
        std::uint32_t count = 0;
        std::uint32_t flags = 0;
    };

    struct ValidationStatus
    {
        std::uint32_t errorFlags = 0;
        std::uint32_t validatedCells = 0;
    };

    struct TriangleRecord
    {
        std::array<float, 4> a{}, b{}, c{};
    };

    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    static_assert(sizeof(std::uint32_t) == 4);
    static_assert(sizeof(WorkRecord) == 8 && offsetof(WorkRecord, flags) == 4);
    static_assert(sizeof(ValidationStatus) == 8 && offsetof(ValidationStatus, validatedCells) == 4);
    static_assert(sizeof(TriangleRecord) == 48 && offsetof(TriangleRecord, b) == 16 &&
                  offsetof(TriangleRecord, c) == 32);

    struct Layout
    {
        Cells cells{};
        std::uint32_t cellCount = 0, cellRow = 0, cellSlab = 0;
        std::uint32_t nodeCount = 0, nodeRow = 0, nodeSlab = 0;
        std::uint32_t dispatchGroupsX = 0, maxTriangles = 0;
    };

    struct Buffer
    {
        std::uint32_t count = 0, stride = 0;
        std::uint64_t bytes = 0;
        std::uint64_t rowPitchBytes = 0, slabPitchBytes = 0; // Zero for non-lattice buffers.
    };

    // Nonoverlapping accounting charges supplied by the caller. Include
    // resource placement/alignment overhead, descriptor/constant storage as
    // applicable, and any copy/compaction extras. No implicit GPU rounding.
    struct Reserves
    {
        std::uint64_t oldResidentBytes = 0;
        std::uint64_t retirementBytes = 0;
        std::uint64_t scratchBytes = 0;
        std::uint64_t alignmentBytes = 0;
    };

    struct Allocation
    {
        Layout layout{};
        Buffer samples{}, candidates{}, offsets{}, validation{}, triangles{}, actual{};
        Reserves reserves{};
        std::uint64_t bufferBytes = 0, peakBytes = 0;
    };

    struct WorkView
    {
        const WorkRecord* data = nullptr;
        std::size_t count = 0;
    };

    struct Offsets
    {
        std::vector<std::uint32_t> perCell;
        std::uint32_t totalReserved = 0;
    };

    enum class Status
    {
        Ok, InvalidLayout, InvalidInput, InvalidCellWork, InvalidReservation, BudgetExceeded, ByteOverflow
    };

    [[nodiscard]] inline Status Describe(Cells cells, Layout& out) noexcept
    {
        const auto x = cells[0], y = cells[1], z = cells[2];
        if (!x || !y || !z || x > MaxCells || y > MaxCells || z > MaxCells || x > MaxCells / y)
            return Status::InvalidLayout;
        const auto cellSlab = x * y;
        if (cellSlab > MaxCells / z)
            return Status::InvalidLayout;

        // These additions are bounded by (MaxCells + 1). The node product
        // checks mirror the shader before any intermediate can wrap.
        const auto nx = x + 1u, ny = y + 1u, nz = z + 1u;
        constexpr auto maxIndex = (std::numeric_limits<std::uint32_t>::max)();
        if (nx > maxIndex / ny)
            return Status::InvalidLayout;
        const auto nodeSlab = nx * ny;
        if (nodeSlab > maxIndex / nz)
            return Status::InvalidLayout;
        const auto cellCount = cellSlab * z;
        const auto groups = 1u + (cellCount - 1u) / ThreadsPerGroup;
        out = {cells, cellCount, x, cellSlab, nodeSlab * nz, nx, nodeSlab,
               groups, cellCount * MaxTrianglesPerCell};
        return Status::Ok;
    }

    namespace Detail
    {
        inline Buffer MakeBuffer(std::uint32_t count, std::uint32_t stride,
                                 std::uint32_t row = 0, std::uint32_t slab = 0) noexcept
        {
            // Products of two uint32_t factors all fit in uint64_t.
            return {count, stride, std::uint64_t(count) * stride,
                    std::uint64_t(row) * stride, std::uint64_t(slab) * stride};
        }

        inline bool Add(std::uint64_t& running, std::uint64_t amount) noexcept
        {
            if (amount > (std::numeric_limits<std::uint64_t>::max)() - running)
                return false;
            running += amount;
            return true;
        }

        inline bool Readable(WorkView work, std::uint32_t cellCount) noexcept
        {
            return work.data && work.count == cellCount;
        }

        inline Status CountCandidates(const Layout& layout, WorkView work, std::optional<std::uint32_t> expected,
                                      std::uint32_t& total) noexcept
        {
            if (!Readable(work, layout.cellCount))
                return Status::InvalidInput;
            if (expected && *expected > layout.maxTriangles)
                return Status::InvalidReservation;
            std::uint32_t sum = 0;
            for (std::size_t i = 0; i < work.count; ++i)
            {
                const auto& c = work.data[i];
                if (c.flags || c.count > MaxTrianglesPerCell)
                    return Status::InvalidCellWork;
                // cellCount * MaxTrianglesPerCell was verified by Describe.
                sum += c.count;
            }
            if (expected && *expected != sum)
                return Status::InvalidReservation;
            total = sum;
            return Status::Ok;
        }
    }

    // Buffer bytes are logical shader payloads, not GPU allocation telemetry.
    // Charges account for staging and residency at peak, even if a renderer
    // can release/alias some buffers earlier. If verified reservations are
    // empty, omit the emitter dispatch and the zero-byte triangle payload;
    // no zero-sized native buffer/UAV is implied.
    [[nodiscard]] inline Status Plan(Cells cells, std::uint32_t reservedTriangles, std::uint64_t budgetBytes,
                                     Reserves reserves, Allocation& out) noexcept
    {
        Allocation next;
        const auto described = Describe(cells, next.layout);
        if (described != Status::Ok)
            return described;
        const auto& layout = next.layout;
        if (reservedTriangles > layout.maxTriangles)
            return Status::InvalidReservation;

        next.samples = Detail::MakeBuffer(layout.nodeCount, sizeof(float), layout.nodeRow, layout.nodeSlab);
        next.candidates = Detail::MakeBuffer(layout.cellCount, sizeof(WorkRecord), layout.cellRow, layout.cellSlab);
        next.offsets = Detail::MakeBuffer(layout.cellCount, sizeof(std::uint32_t), layout.cellRow, layout.cellSlab);
        next.validation = Detail::MakeBuffer(2, sizeof(std::uint32_t)); // RWByteAddressBuffer: error OR, valid count.
        next.triangles = Detail::MakeBuffer(reservedTriangles, sizeof(TriangleRecord));
        next.actual = Detail::MakeBuffer(layout.cellCount, sizeof(WorkRecord), layout.cellRow, layout.cellSlab);
        next.reserves = reserves;

        for (const auto bytes : {next.samples.bytes, next.candidates.bytes, next.offsets.bytes,
                                 next.validation.bytes, next.triangles.bytes, next.actual.bytes})
            if (!Detail::Add(next.bufferBytes, bytes))
                return Status::ByteOverflow;
        next.peakBytes = next.bufferBytes;
        for (const auto bytes : {reserves.oldResidentBytes, reserves.retirementBytes, reserves.scratchBytes,
                                 reserves.alignmentBytes})
            if (!Detail::Add(next.peakBytes, bytes))
                return Status::ByteOverflow;
        if (next.peakBytes > budgetBytes)
            return Status::BudgetExceeded;
        out = next;
        return Status::Ok;
    }

    // CPU validation/fallback only. Establish the exact reservation total,
    // then emit exclusive offsets in X-fastest dispatch order. No sentinel
    // offset: the shader reads totalReserved for the final cell. Inputs must
    // remain immutable, including between this validation and emission.
    [[nodiscard]] inline Status BuildOffsets(Cells cells, WorkView candidates, std::optional<std::uint32_t> expectedReserved,
                                              Offsets& out)
    {
        Layout layout;
        const auto described = Describe(cells, layout);
        if (described != Status::Ok)
            return described;
        Offsets next;
        const auto verified = Detail::CountCandidates(layout, candidates, expectedReserved, next.totalReserved);
        if (verified != Status::Ok)
            return verified;
        try
        {
            next.perCell.resize(layout.cellCount);
        }
        catch (const std::bad_alloc&)
        {
            return Status::BudgetExceeded;
        }

        std::uint32_t offset = 0;
        for (std::size_t i = 0; i < candidates.count; ++i)
        {
            next.perCell[i] = offset;
            offset += candidates.data[i].count;
        }
        out = std::move(next);
        return Status::Ok;
    }

    // Validate actual emitted records against the same candidate batch and
    // reservation total. This count does not make reservation holes drawable;
    // callers still need compaction or explicit hole-aware drawing.
    [[nodiscard]] inline Status ValidateActual(Cells cells, WorkView candidates, WorkView actual,
                                                std::uint32_t reservedTriangles, std::uint32_t& totalEmitted) noexcept
    {
        Layout layout;
        const auto described = Describe(cells, layout);
        if (described != Status::Ok)
            return described;
        if (!Detail::Readable(actual, layout.cellCount))
            return Status::InvalidInput;
        std::uint32_t confirmedReserved = 0;
        const auto verified = Detail::CountCandidates(layout, candidates, reservedTriangles, confirmedReserved);
        if (verified != Status::Ok)
            return verified;

        std::uint32_t emitted = 0;
        for (std::size_t i = 0; i < actual.count; ++i)
        {
            const auto& a = actual.data[i];
            if (a.flags || a.count > candidates.data[i].count || a.count > confirmedReserved - emitted)
                return Status::InvalidCellWork;
            emitted += a.count;
        }
        totalEmitted = emitted;
        return Status::Ok;
    }
}
