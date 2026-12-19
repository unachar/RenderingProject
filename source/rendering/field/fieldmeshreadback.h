#pragma once

#include "fieldmeshbudget.h"
#include "fieldsurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

namespace UnifiedField::FieldMeshReadback
{
    namespace Budget = FieldMeshBudget;

    struct PackedView
    {
        const void* data = nullptr;
        std::size_t bytes = 0;
        std::uint32_t stride = sizeof(Budget::TriangleRecord);
        std::uint32_t triangles = 0;
    };

    struct Limits
    {
        std::uint32_t maxTriangles = 48u * 1024u;
        std::uint64_t maxPeakBytes = 32u * 1024u * 1024u;
    };

    // Logical CPU byte accounting, not process RSS or VRAM. The old output
    // and the borrowed readback both coexist with the new CPU mesh. The
    // shared normal pass also makes a temporary uint32 remap. A native caller
    // must separately budget its mapped resources, allocator and upload path.
    struct Statistics
    {
        std::uint64_t readbackBytes = 0;
        std::uint64_t previousMeshBytes = 0;
        std::uint64_t decodedMeshBytes = 0;
        std::uint64_t normalScratchBytes = 0;
        std::uint64_t peakBytes = 0;
    };

    enum class Status { Ok, Empty, InvalidGrid, InvalidReadback, InvalidTriangle, InvalidSample, LimitExceeded };

    namespace Detail
    {
        inline bool Add(std::uint64_t& total, std::uint64_t bytes) noexcept
        {
            if (bytes > (std::numeric_limits<std::uint64_t>::max)() - total)
                return false;
            total += bytes;
            return true;
        }

        template<class T>
        inline bool Charge(std::uint64_t& bytes, std::size_t count) noexcept
        {
            if (count > (std::numeric_limits<std::uint64_t>::max)() / sizeof(T))
                return false;
            return Add(bytes, std::uint64_t(count) * sizeof(T));
        }

        inline bool MeshCapacity(const FieldSurface::Mesh& mesh, std::uint64_t& bytes) noexcept
        {
            return Charge<FieldSurface::Vertex>(bytes, mesh.vertices.capacity()) &&
                   Charge<std::uint32_t>(bytes, mesh.indices.capacity());
        }

        inline bool Peak(Statistics& stats) noexcept
        {
            stats.peakBytes = 0;
            return Add(stats.peakBytes, stats.readbackBytes) &&
                   Add(stats.peakBytes, stats.previousMeshBytes) &&
                   Add(stats.peakBytes, stats.decodedMeshBytes) &&
                   Add(stats.peakBytes, stats.normalScratchBytes);
        }

        inline bool Position(const std::array<float, 4>& input, const FieldSurface::Grid& grid,
                             const FieldSurface::Vec3& span, FieldSurface::Vec3& out) noexcept
        {
            // Exactly one is both the GPU position ABI and an essential
            // guard against a zero-cleared but unwritten output record.
            if (input[3] != 1.0f)
                return false;
            const std::array<double, 3> cells{double(grid.cellsX), double(grid.cellsY), double(grid.cellsZ)};
            for (std::size_t i = 0; i < cells.size(); ++i)
                if (!(double(input[i]) >= 0.0 && double(input[i]) <= cells[i]))
                    return false;

            const auto axis = [](double f, double min, double max, double width, double n)
            {
                if (f == 0)
                    return min;
                if (f == n)
                    return max;
                return min + width * (f / n);
            };
            out = {axis(input[0], grid.min.x, grid.max.x, span.x, cells[0]),
                   axis(input[1], grid.min.y, grid.max.y, span.y, cells[1]),
                   axis(input[2], grid.min.z, grid.max.z, span.z, cells[2])};
            return FieldSurface::detail::finite(out);
        }
    }

    // Decode verified, hole-free 48-byte GPU triangles after the caller has
    // validated the generation, shader statuses and completion fence. That
    // proof is external: valid-looking stale bytes are not an attestation.
    // 'bytes' is the exact logical mapped range, not padded allocation size.
    // 'sample' is the same immutable continuous field in local metre units,
    // including its halo. Coordinate conversion preserves per-face order and
    // outward winding. This adapter does not reclassify cells or weld edges.
    // Empty is a distinct successful result. On failures both outputs retain
    // their previous value; an invalid face rejects the entire batch.
    template<class Sample>
    [[nodiscard]] Status Decode(const FieldSurface::Grid& grid, PackedView packed, Sample&& sample,
                                FieldSurface::Mesh& out, Statistics& statistics, Limits limits = {})
    {
        Budget::Layout layout;
        if (Budget::Describe({grid.cellsX, grid.cellsY, grid.cellsZ}, layout) != Budget::Status::Ok)
            return Status::InvalidGrid;
        const FieldSurface::Vec3 span = FieldSurface::detail::sub(grid.max, grid.min);
        if (!FieldSurface::detail::finite(grid.min) || !FieldSurface::detail::finite(grid.max) || !FieldSurface::detail::finite(span) ||
            !(span.x > 0 && span.y > 0 && span.z > 0))
            return Status::InvalidGrid;
        const FieldSurface::Vec3 h{span.x / grid.cellsX / 128.0, span.y / grid.cellsY / 128.0, span.z / grid.cellsZ / 128.0};
        if (!(h.x > 0 && h.y > 0 && h.z > 0))
            return Status::InvalidGrid;
        constexpr auto maxVertices = FieldSurface::Limits{}.maxVertices;
        if (packed.triangles > layout.maxTriangles || packed.triangles > limits.maxTriangles ||
            packed.triangles > maxVertices / 3u)
            return Status::LimitExceeded;
        const auto requestedReadback = std::uint64_t(packed.triangles) * sizeof(Budget::TriangleRecord);
        // Native shader buffer bytes are little-endian binary32; rejecting a
        // differently ordered host avoids silently decoding the wrong ABI.
        constexpr std::uint32_t endianProbe = 1;
        if (packed.stride != sizeof(Budget::TriangleRecord) || packed.bytes != requestedReadback ||
            (requestedReadback && !packed.data) ||
            *reinterpret_cast<const unsigned char*>(&endianProbe) != 1)
            return Status::InvalidReadback;

        Statistics measured;
        measured.readbackBytes = requestedReadback;
        if (!Detail::MeshCapacity(out, measured.previousMeshBytes))
            return Status::LimitExceeded;
        if (!packed.triangles)
        {
            // No new allocation is needed to replace an output with empty.
            measured.peakBytes = measured.previousMeshBytes;
            out = {};
            statistics = measured;
            return Status::Empty;
        }

        const std::size_t vertexCount = std::size_t(packed.triangles) * 3;
        if (!Detail::Charge<FieldSurface::Vertex>(measured.decodedMeshBytes, vertexCount) ||
            !Detail::Charge<std::uint32_t>(measured.decodedMeshBytes, vertexCount) ||
            !Detail::Charge<std::uint32_t>(measured.normalScratchBytes, vertexCount) ||
            !Detail::Peak(measured) || measured.peakBytes > limits.maxPeakBytes)
            return Status::LimitExceeded;

        FieldSurface::Mesh next;
        try
        {
            next.vertices.reserve(vertexCount);
            next.indices.reserve(vertexCount);
            measured.decodedMeshBytes = 0;
            if (!Detail::MeshCapacity(next, measured.decodedMeshBytes) ||
                !Detail::Peak(measured) || measured.peakBytes > limits.maxPeakBytes)
                return Status::LimitExceeded;

            const auto* bytes = static_cast<const unsigned char*>(packed.data);
            for (std::size_t i = 0; i < packed.triangles; ++i)
            {
                // A single record in stack storage is sufficient. No full
                // CPU copy of the packed buffer or alignment of its pointer.
                Budget::TriangleRecord record;
                std::memcpy(&record, bytes + i * sizeof(record), sizeof(record));
                FieldSurface::Vec3 a, b, c;
                if (!Detail::Position(record.a, grid, span, a) || !Detail::Position(record.b, grid, span, b) ||
                    !Detail::Position(record.c, grid, span, c) ||
                    FieldSurface::detail::magnitudeScale(FieldSurface::detail::triangleNormal(a, b, c)) == 0.0)
                    return Status::InvalidTriangle;
                for (const FieldSurface::Vec3 p : {a, b, c})
                {
                    next.indices.push_back(static_cast<std::uint32_t>(next.vertices.size()));
                    next.vertices.push_back({p, {}});
                }
            }
            const auto normalStatus = FieldSurface::detail::finishMesh(next, std::forward<Sample>(sample), h,
                                                        [](FieldSurface::Vec3 v) { return v; });
            if (normalStatus == FieldSurface::Status::InvalidGrid)
                return Status::InvalidGrid;
            if (normalStatus != FieldSurface::Status::Ok)
                return Status::InvalidSample;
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
        statistics = measured;
        return Status::Ok;
    }
}
