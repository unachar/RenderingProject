#pragma once

#include "fieldmeshbudget.h"

#include <cstdint>

namespace UnifiedField::FieldMeshDispatch
{
    // Only pass status fetched from the job's own readback allocation after
    // comparing the graphics fence and confirming the device is still usable.
    // A complete counter is not a substitute for a completed command list.
    // Tickets must be nonzero, monotonic and not reused while in flight.
    struct Ticket
    {
        std::uint64_t revision = 0;
        std::uint64_t fence = 0;
    };

    enum class Status : std::uint8_t
    {
        Ready, Empty, Pending, Stale, InvalidInput, InvalidScan, InvalidEmission, BudgetExceeded
    };

    struct DispatchCounts
    {
        std::uint32_t classifierGroups = 0, scanGroups = 0, scanSumsGroups = 0, emitGroups = 0;
        std::uint32_t compactGroups = 0;
    };

    [[nodiscard]] inline Status GetDispatchCounts(FieldMeshBudget::Cells cells, DispatchCounts& out) noexcept
    {
        FieldMeshBudget::Layout layout;
        if (FieldMeshBudget::Describe(cells, layout) != FieldMeshBudget::Status::Ok)
            return Status::InvalidInput;
        const auto blocks = 1u + (layout.cellCount - 1u) / FieldMeshBudget::ScanThreadsPerGroup;
        out = {layout.dispatchGroupsX, blocks, 1u, layout.dispatchGroupsX, layout.dispatchGroupsX};
        return Status::Ready;
    }

    namespace Detail
    {
        [[nodiscard]] inline Status CheckTicket(Ticket ticket, std::uint64_t requestedRevision,
                                               std::uint64_t completedFence) noexcept
        {
            if (!ticket.revision || !ticket.fence || !requestedRevision)
                return Status::InvalidInput;
            if (ticket.revision != requestedRevision)
                return Status::Stale;
            if (completedFence < ticket.fence)
                return Status::Pending;
            return Status::Ready;
        }

        [[nodiscard]] inline bool CompleteScan(const FieldMeshBudget::ScanStatusRecord& status,
                                               const FieldMeshBudget::Layout& layout) noexcept
        {
            const auto blocks = 1u + (layout.cellCount - 1u) / FieldMeshBudget::ScanThreadsPerGroup;
            return !status.errorFlags && status.approved == 1u &&
                   status.scannedBlocks == blocks && status.scatteredBlocks == blocks;
        }
    }

    // The candidate proof permits allocation of Emit buffers, not publication.
    // An empty, fully completed candidate scan is distinguishable from failure;
    // no emitter work or zero-byte triangle buffer is required in that case.
    [[nodiscard]] inline Status CheckCandidates(Ticket ticket, std::uint64_t requestedRevision,
                                                 std::uint64_t completedFence, FieldMeshBudget::Cells cells,
                                                 const FieldMeshBudget::ScanStatusRecord& scan,
                                                 std::uint32_t triangleLimit, std::uint32_t& reserved) noexcept
    {
        const auto stage = Detail::CheckTicket(ticket, requestedRevision, completedFence);
        if (stage != Status::Ready)
            return stage;
        FieldMeshBudget::Layout layout;
        if (FieldMeshBudget::Describe(cells,layout) != FieldMeshBudget::Status::Ok ||
            triangleLimit > layout.maxTriangles)
            return Status::InvalidInput;
        if (!Detail::CompleteScan(scan,layout) || scan.total > layout.maxTriangles)
            return Status::InvalidScan;
        if (scan.total > triangleLimit)
            return Status::BudgetExceeded;
        reserved = scan.total;
        return scan.total ? Status::Ready : Status::Empty;
    }

    // The actual proof needs both the reservation-validation stage and the
    // output-count scan. It permits dispatch of compaction, not an engine draw.
    // Do not reuse this as proof that the compact pass wrote its output.
    [[nodiscard]] inline Status CheckEmitted(Ticket ticket, std::uint64_t requestedRevision,
                                              std::uint64_t completedFence, FieldMeshBudget::Cells cells,
                                              const FieldMeshBudget::ValidationStatus& reservations,
                                              const FieldMeshBudget::ScanStatusRecord& scan,
                                              std::uint32_t candidateTotal, std::uint32_t& packed) noexcept
    {
        const auto stage = Detail::CheckTicket(ticket, requestedRevision, completedFence);
        if (stage != Status::Ready)
            return stage;
        FieldMeshBudget::Layout layout;
        if (FieldMeshBudget::Describe(cells,layout) != FieldMeshBudget::Status::Ok ||
            !candidateTotal || candidateTotal > layout.maxTriangles)
            return Status::InvalidInput;
        if (reservations.errorFlags || reservations.validatedCells != layout.cellCount)
            return Status::InvalidEmission;
        if (!Detail::CompleteScan(scan,layout) || scan.total > candidateTotal)
            return Status::InvalidScan;
        packed = scan.total;
        return scan.total ? Status::Ready : Status::Empty;
    }
}
