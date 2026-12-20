#pragma once

#include "planetfield.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

namespace UnifiedField::PlanetTransition
{
    using PlanetField::Index3;
    using Tetrahedron = std::array<Index3, 4>;
    inline constexpr std::size_t MaxTetrahedra = 48;

    // Face bits: 2*axis + side (side 0 = low, 1 = high).
    // Edge bits: 4*axis + sideU + 2*sideV (axis runs along the edge;
    // U=(axis+1)%3 and V=(axis+2)%3 are its other two coordinates).
    constexpr std::uint8_t FaceBit(unsigned axis, unsigned side) noexcept
    {
        return axis < 3 && side < 2 ? static_cast<std::uint8_t>(1u << (2u * axis + side)) : 0;
    }

    constexpr std::uint16_t EdgeBit(unsigned axis, unsigned sideU, unsigned sideV) noexcept
    {
        return axis < 3 && sideU < 2 && sideV < 2 ?
            static_cast<std::uint16_t>(1u << (4u * axis + sideU + 2u * sideV)) : 0;
    }

    constexpr std::uint16_t FaceEdges(unsigned axis, unsigned side) noexcept
    {
        if (!FaceBit(axis, side))
            return 0;
        const unsigned u = (axis + 1u) % 3u;
        const unsigned v = (axis + 2u) % 3u;
        return static_cast<std::uint16_t>(EdgeBit(u, 0, side) | EdgeBit(u, 1, side) |
                                          EdgeBit(v, side, 0) | EdgeBit(v, side, 1));
    }

    constexpr std::uint16_t RequiredSplitEdges(std::uint8_t fineFaces) noexcept
    {
        std::uint16_t result = 0;
        for (unsigned axis = 0; axis != 3; ++axis)
            for (unsigned side = 0; side != 2; ++side)
                if (fineFaces & FaceBit(axis, side))
                    result |= FaceEdges(axis, side);
        return result;
    }

    struct Cell
    {
        Index3 origin{};                // Absolute minimum corner in finest-grid indices.
        Index3 phase{};                 // Shared phase; (origin - phase) is a multiple of 2^lod.
        std::uint32_t lod = 0;           // Spacing is 2^lod in the same lattice units.
        std::uint8_t fineFaces = 0;      // Face has four neighbors of half this cell's width.
        std::uint16_t splitEdges = 0;   // Global edge decisions, including edge-only neighbors.
    };

    enum class Status { Ok, InvalidCell, BufferTooSmall };

    namespace Detail
    {
        // Local node coordinates are always 0, 1, or 2, including all edge
        // midpoints and the cell center. Use these integers for winding to
        // avoid determinant overflow at large absolute coordinates.
        using Node = std::array<unsigned, 3>;
        using Triangle = std::array<Node, 3>;
        using Segment = std::array<Node, 2>;

        inline constexpr unsigned Regular[6][4] = {
            {0,1,3,7}, {0,1,5,7}, {0,2,3,7},
            {0,2,6,7}, {0,4,5,7}, {0,4,6,7}
        };

        constexpr Node Corner(unsigned index) noexcept
        {
            return {2u * (index & 1u), 2u * ((index >> 1u) & 1u), 2u * ((index >> 2u) & 1u)};
        }

        constexpr Node FaceNode(unsigned axis, unsigned side, unsigned u, unsigned v) noexcept
        {
            Node p{};
            p[axis] = 2u * side;
            p[(axis + 1u) % 3u] = u;
            p[(axis + 2u) % 3u] = v;
            return p;
        }

        constexpr unsigned CountBits(std::uint16_t value) noexcept
        {
            unsigned count = 0;
            for (; value; value >>= 1u)
                count += value & 1u;
            return count;
        }

        constexpr bool InRange(std::int64_t x) noexcept
        {
            return x >= -PlanetField::Lattice::MaxIndex && x <= PlanetField::Lattice::MaxIndex;
        }

        constexpr bool ValidAxis(std::int64_t origin, std::int64_t phase, std::int64_t size) noexcept
        {
            // Both inputs are bounded before subtraction. Check the far end
            // before it can be passed to the existing exact-lattice sampler.
            return InRange(origin) && InRange(phase) && origin <= PlanetField::Lattice::MaxIndex - size &&
                   (origin - phase) % size == 0;
        }

        inline int Determinant(const Node& a, const Node& b, const Node& c, const Node& d) noexcept
        {
            const auto subtract = [](const Node& p, const Node& q) {
                return std::array<int, 3>{static_cast<int>(p[0]) - static_cast<int>(q[0]),
                                         static_cast<int>(p[1]) - static_cast<int>(q[1]),
                                         static_cast<int>(p[2]) - static_cast<int>(q[2])};
            };
            const auto x = subtract(b, a);
            const auto y = subtract(c, a);
            const auto z = subtract(d, a);
            return x[0] * (y[1] * z[2] - y[2] * z[1]) +
                   x[1] * (y[2] * z[0] - y[0] * z[2]) +
                   x[2] * (y[0] * z[1] - y[1] * z[0]);
        }

        inline std::uint16_t LocalEdgeBit(const Segment& edge) noexcept
        {
            unsigned changing = 3;
            for (unsigned axis = 0; axis != 3; ++axis)
            {
                if (edge[0][axis] == edge[1][axis])
                    continue;
                if (changing != 3)
                    return 0; // Do not split the pre-existing face diagonal.
                changing = axis;
            }
            return changing == 3 ? 0 :
                EdgeBit(changing, edge[0][(changing + 1u) % 3u] / 2u, edge[0][(changing + 2u) % 3u] / 2u);
        }

        template<class Emit>
        void SplitTriangle(Triangle original, std::uint16_t splitEdges, Emit emit) noexcept
        {
            // Each original half-face has two cube edges and one diagonal;
            // splitting both edges gives at most three child triangles.
            std::array<Triangle, 3> triangles{};
            triangles[0] = original;
            std::size_t count = 1;
            std::array<Segment, 3> segments{
                Segment{original[0], original[1]}, Segment{original[1], original[2]},
                Segment{original[2], original[0]}
            };
            for (auto& segment : segments)
                if (segment[1] < segment[0])
                    std::swap(segment[0], segment[1]);
            // Order by canonical endpoints, not by viewing direction: neighbors
            // across the face must choose the same triangulation with two splits.
            if (segments[1] < segments[0]) std::swap(segments[0], segments[1]);
            if (segments[2] < segments[1]) std::swap(segments[1], segments[2]);
            if (segments[1] < segments[0]) std::swap(segments[0], segments[1]);
            for (const auto& segment : segments)
            {
                if (!(splitEdges & LocalEdgeBit(segment)))
                    continue;
                const auto& a = segment[0];
                const auto& b = segment[1];
                const Node m{(a[0] + b[0]) / 2u, (a[1] + b[1]) / 2u, (a[2] + b[2]) / 2u};
                for (std::size_t i = 0; i != count; ++i)
                {
                    const auto& tri = triangles[i];
                    if (std::find(tri.begin(), tri.end(), a) == tri.end() ||
                        std::find(tri.begin(), tri.end(), b) == tri.end())
                        continue;
                    const auto c = *std::find_if(tri.begin(), tri.end(),
                                                  [&](const Node& p) { return p != a && p != b; });
                    triangles[i] = {a, m, c};
                    triangles[count++] = {m, b, c};
                    break;
                }
            }
            for (std::size_t i = 0; i != count; ++i)
                emit(triangles[i]);
        }
    }

    // Reconstruct a cell from an immutable, strongly 2:1 balanced cut
    // (including edge/corner contacts). Every incident coarse cell must apply
    // the same split decision to a shared edge. This function validates a
    // single cell, not surrounding topology; it adds no skirts or surface data.
    // Output uses positive signed tetrahedral volume. On failure count is zero
    // and caller storage is untouched. This needs no allocation.
    inline Status Build(const Cell& cell, Tetrahedron* out, std::size_t capacity, std::size_t& count) noexcept
    {
        using namespace Detail;
        count = 0;
        if (cell.lod >= 52 || (cell.fineFaces & 0xc0u) || (cell.splitEdges & 0xf000u) ||
            (!cell.lod && (cell.fineFaces || cell.splitEdges)))
            return Status::InvalidCell;
        const auto requiredEdges = RequiredSplitEdges(cell.fineFaces);
        if ((cell.splitEdges & requiredEdges) != requiredEdges)
            return Status::InvalidCell;

        const std::int64_t size = std::int64_t{1} << cell.lod;
        if (!ValidAxis(cell.origin.x, cell.phase.x, size) || !ValidAxis(cell.origin.y, cell.phase.y, size) ||
            !ValidAxis(cell.origin.z, cell.phase.z, size))
            return Status::InvalidCell;

        std::size_t required = 6;
        if (cell.splitEdges)
        {
            required = 0;
            for (unsigned axis = 0; axis != 3; ++axis)
                for (unsigned side = 0; side != 2; ++side)
                    required += cell.fineFaces & FaceBit(axis, side) ? 8u :
                        2u + CountBits(cell.splitEdges & FaceEdges(axis, side));
        }
        if (!out || required > capacity)
            return Status::BufferTooSmall;

        const std::array<std::int64_t, 3> offsets{0, size / 2, size};
        const auto latticeNode = [&](const Node& p) -> Index3 {
            return {cell.origin.x + offsets[p[0]], cell.origin.y + offsets[p[1]], cell.origin.z + offsets[p[2]]};
        };
        const auto write = [&](Node a, Node b, Node c, Node d) {
            if (Determinant(a, b, c, d) < 0)
                std::swap(c, d);
            out[count++] = {latticeNode(a), latticeNode(b), latticeNode(c), latticeNode(d)};
        };
        if (!cell.splitEdges)
        {
            for (const auto& t : Regular)
                write(Corner(t[0]), Corner(t[1]), Corner(t[2]), Corner(t[3]));
            return Status::Ok;
        }

        const auto cone = [&](const Triangle& t) { write({1,1,1}, t[0], t[1], t[2]); };
        for (unsigned axis = 0; axis != 3; ++axis)
        {
            for (unsigned side = 0; side != 2; ++side)
            {
                const auto p = [=](unsigned u, unsigned v) { return FaceNode(axis, side, u, v); };
                if (cell.fineFaces & FaceBit(axis, side))
                {
                    for (unsigned u = 0; u != 2; ++u)
                        for (unsigned v = 0; v != 2; ++v)
                        {
                            cone({p(u,v), p(u+1,v), p(u+1,v+1)});
                            cone({p(u,v), p(u+1,v+1), p(u,v+1)});
                        }
                }
                else
                {
                    SplitTriangle({p(0,0), p(2,0), p(2,2)}, cell.splitEdges, cone);
                    SplitTriangle({p(0,0), p(2,2), p(0,2)}, cell.splitEdges, cone);
                }
            }
        }
        return Status::Ok;
    }
}
