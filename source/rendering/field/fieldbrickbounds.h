#pragma once

#include "fieldgrid.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <optional>
#include <utility>
#include <vector>

namespace UnifiedField::FieldBrickBounds
{
    using Index = std::array<std::size_t, 3>;

    // Half-open range of cells in the source lattice. The node at end is
    // included when certifying the cell immediately before it.
    struct CellBox
    {
        Index begin{}, end{};
    };

    inline constexpr std::size_t MaxAxisNodes = 65537;
    inline constexpr std::size_t MaxBrickCells = 64;
    inline constexpr std::size_t MaxBricks = 262144;
    inline constexpr std::size_t MaxNodeReads = 16777216;

    struct Limits
    {
        std::size_t maxBricks = MaxBricks;
        std::size_t maxNodeReads = MaxNodeReads;
    };

    struct Request
    {
        CellBox cells{};
        std::size_t brickCells = 8; // Side length in cells, not nodes.
        Limits limits{};
        std::uint64_t sourceRevision = 0;
    };

    struct Bounds
    {
        double minimum = std::numeric_limits<double>::quiet_NaN();
        double maximum = std::numeric_limits<double>::quiet_NaN();

        [[nodiscard]] bool IsExactlyZero() const noexcept
        {
            return minimum == 0.0 && maximum == 0.0;
        }
    };

    enum class Status { Ok, InvalidRequest, InvalidSample, LimitExceeded };

    class Directory;
    template<class Fetch>
    [[nodiscard]] Status Build(const FieldGrid::Layout& layout, FieldKind kind, const Request& request,
                               Fetch&& fetch, Directory& out);

    // Flat, read-only metadata; no scalar/voxel storage is retained. The
    // caller must keep the source immutable through construction and use,
    // and use a new revision after it changes. A directory is valid only for
    // the exact trilinear lattice and channel from which it was constructed.
    // It does not bound higher-order reconstruction, coordinate warps, other
    // media channels, or boundary behavior outside the selected cell cover.
    class Directory
    {
        template<class Fetch>
        friend Status Build(const FieldGrid::Layout&, FieldKind, const Request&, Fetch&&, Directory&);

    public:
        Directory() = default;

        [[nodiscard]] bool IsValid() const noexcept { return !m_Bounds.empty(); }
        [[nodiscard]] std::size_t Size() const noexcept { return m_Bounds.size(); }
        [[nodiscard]] FieldKind Kind() const noexcept { return m_Kind; }
        [[nodiscard]] std::uint64_t SourceRevision() const noexcept { return m_SourceRevision; }
        [[nodiscard]] const FieldGrid::Layout& GridLayout() const noexcept { return m_Layout; }
        [[nodiscard]] const CellBox& ClippedCells() const noexcept { return m_Cells; }
        [[nodiscard]] const Index& BrickShape() const noexcept { return m_BrickShape; }

        // Brick coordinates start at zero in the clipped directory. Terminal
        // bricks may have fewer cells; this returns their actual coverage.
        [[nodiscard]] std::optional<CellBox> BrickCellsAt(const Index& brick) const noexcept
        {
            if (!HasBrick(brick))
                return std::nullopt;
            return CellsForBrick(brick);
        }

        [[nodiscard]] const Bounds* FindBrick(const Index& brick) const noexcept
        {
            if (!HasBrick(brick))
                return nullptr;
            const std::size_t i = (brick[2] * m_BrickShape[1] + brick[1]) * m_BrickShape[0] + brick[0];
            return &m_Bounds[i];
        }

        // Cell coordinates are absolute lattice cell indices, not world metres.
        // An out-of-clip query never clamps or fabricates a vacuum bound.
        [[nodiscard]] const Bounds* FindCell(const Index& cell) const noexcept
        {
            if (!IsValid())
                return nullptr;
            Index brick{};
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                if (cell[axis] < m_Cells.begin[axis] || cell[axis] >= m_Cells.end[axis])
                    return nullptr;
                brick[axis] = (cell[axis] - m_Cells.begin[axis]) / m_BrickCells;
            }
            return FindBrick(brick);
        }

        // Exact +0 and -0 are both vacuum for emission/extinction. To skip
        // optical work, independently certify both channels for the same
        // covered interval and source revision; a zero density alone is
        // not evidence that other source terms are zero.
        [[nodiscard]] bool CertifiesZeroCell(const Index& cell, FieldKind kind,
                                             std::uint64_t sourceRevision) const noexcept
        {
            if (kind != m_Kind || sourceRevision != m_SourceRevision)
                return false;
            const auto* bounds = FindCell(cell);
            return bounds && bounds->IsExactlyZero();
        }

    private:
        bool HasBrick(const Index& brick) const noexcept
        {
            return IsValid() && brick[0] < m_BrickShape[0] &&
                   brick[1] < m_BrickShape[1] && brick[2] < m_BrickShape[2];
        }

        CellBox CellsForBrick(const Index& brick) const noexcept
        {
            CellBox box;
            for (std::size_t axis = 0; axis < 3; ++axis)
            {
                // A valid brick begins strictly before the clip endpoint.
                box.begin[axis] = m_Cells.begin[axis] + brick[axis] * m_BrickCells;
                box.end[axis] = box.begin[axis] +
                    (std::min)(m_BrickCells, m_Cells.end[axis] - box.begin[axis]);
            }
            return box;
        }

        FieldGrid::Layout m_Layout;
        FieldKind m_Kind = FieldKind::Scalar;
        std::uint64_t m_SourceRevision = 0;
        CellBox m_Cells;
        std::size_t m_BrickCells = 0;
        Index m_BrickShape{};
        std::vector<Bounds> m_Bounds;
    };

    namespace Detail
    {
        inline bool MultiplyUnder(std::size_t& product, std::size_t factor, std::size_t limit) noexcept
        {
            if (!factor || product > limit / factor)
                return false;
            product *= factor;
            return true;
        }
    }

    // Fetch(x,y,z) uses the exact same stable node backing as the field being
    // sampled, and returns a typed Sample. A sparse caller must explicitly
    // return its known background; missing data or a nonfinite sample is an
    // error, even on a shared border. A failed build preserves 'out'.
    template<class Fetch>
    [[nodiscard]] Status Build(const FieldGrid::Layout& layout, FieldKind kind, const Request& request,
                               Fetch&& fetch, Directory& out)
    {
        if (!FieldGrid::Detail::IsContinuous(kind) || !request.brickCells || request.brickCells > MaxBrickCells)
            return Status::InvalidRequest;
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            if (layout.shape[axis] < 2 || request.cells.begin[axis] >= request.cells.end[axis] ||
                request.cells.end[axis] >= layout.shape[axis])
                return Status::InvalidRequest;
            if (layout.shape[axis] > MaxAxisNodes)
                return Status::LimitExceeded;
        }
        if (!FieldGrid::Domain(layout).IsValid())
            return Status::InvalidRequest;

        Directory next;
        next.m_Layout = layout;
        next.m_Kind = kind;
        next.m_SourceRevision = request.sourceRevision;
        next.m_Cells = request.cells;
        next.m_BrickCells = request.brickCells;

        const auto maxBricks = (std::min)(request.limits.maxBricks, MaxBricks);
        const auto maxReads = (std::min)(request.limits.maxNodeReads, MaxNodeReads);
        std::size_t entries = 1, reads = 1;
        for (std::size_t axis = 0; axis < 3; ++axis)
        {
            const auto cells = next.m_Cells.end[axis] - next.m_Cells.begin[axis];
            const auto blocks = 1 + (cells - 1) / next.m_BrickCells;
            next.m_BrickShape[axis] = blocks;
            // Every block reads its own right endpoint, even if the next block
            // also reads that node as its left endpoint. Therefore total node
            // work is the product of (covered cells + bricks) along each axis.
            if (!Detail::MultiplyUnder(entries, blocks, maxBricks) ||
                !Detail::MultiplyUnder(reads, cells + blocks, maxReads))
                return Status::LimitExceeded;
        }

        try
        {
            next.m_Bounds.reserve(entries);
            for (std::size_t bz = 0; bz < next.m_BrickShape[2]; ++bz)
                for (std::size_t by = 0; by < next.m_BrickShape[1]; ++by)
                    for (std::size_t bx = 0; bx < next.m_BrickShape[0]; ++bx)
                    {
                        const CellBox b = next.CellsForBrick({bx, by, bz});
                        Bounds values{std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
                        for (std::size_t z = b.begin[2]; z <= b.end[2]; ++z)
                            for (std::size_t y = b.begin[1]; y <= b.end[1]; ++y)
                                for (std::size_t x = b.begin[0]; x <= b.end[0]; ++x)
                                {
                                    const Sample s = fetch(x, y, z);
                                    if (s.kind != kind || !s.IsValid())
                                        return Status::InvalidSample;
                                    values.minimum = (std::min)(values.minimum, s.value);
                                    values.maximum = (std::max)(values.maximum, s.value);
                                }
                        next.m_Bounds.push_back(values);
                    }
        }
        catch (const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }
        catch (...)
        {
            return Status::InvalidSample;
        }

        out = std::move(next);
        return Status::Ok;
    }
}
