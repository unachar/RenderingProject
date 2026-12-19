#pragma once

#include "planetpatch.h"
#include "planetrelief.h"
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace UnifiedField::PlanetPatchPreview
{
    inline constexpr char Name[] = "Planet Patch (Baked)";
    inline constexpr double MetresPerWorldUnit = 4096.0;

    namespace Detail
    {
        inline constexpr double Radius = 6371000.0;
        inline constexpr unsigned Cells = 32;
        inline constexpr double Spacing = 512.0;
        inline constexpr unsigned PerTileTriangles = 16384;
        inline constexpr unsigned MaxVertices = 2 * PerTileTriangles;
        inline constexpr std::size_t MaxIndices = 2u * PerTileTriangles * 3u;

        // Both tiles use the same nearby reference point at mean sea level on the
        // +X side. Rebase before converting to GPU floats; no world origin change.
        inline FieldSurface::Vec3 DisplayPosition(Vec3 origin, FieldSurface::Vec3 v)
        {
            const double x = (origin.x - Radius) + v.x;
            const double y = origin.y + v.y;
            const double z = origin.z + v.z;
            // Swap X/Y and reverse Z, a determinant +1 rotation, so winding stays outward.
            return {y / MetresPerWorldUnit, x / MetresPerWorldUnit, -z / MetresPerWorldUnit};
        }

        inline FieldSurface::Status Append(FieldSurface::Mesh& destination, const PlanetPatch::Result& source)
        {
            using Status = FieldSurface::Status;
            const auto& mesh = source.mesh;
            if (mesh.vertices.empty() || mesh.indices.empty() || mesh.indices.size() % 3u != 0)
                return Status::InvalidSample;
            if (mesh.indices.size() / 3u > PerTileTriangles || mesh.vertices.size() > PerTileTriangles ||
                destination.vertices.size() > MaxVertices - mesh.vertices.size() ||
                destination.indices.size() > MaxIndices - mesh.indices.size())
                return Status::LimitExceeded;
            for (const auto index : mesh.indices)
                if (index >= mesh.vertices.size())
                    return Status::InvalidSample;

            const auto offset = static_cast<std::uint32_t>(destination.vertices.size());
            destination.vertices.reserve(offset + mesh.vertices.size());
            destination.indices.reserve(destination.indices.size() + mesh.indices.size());
            for (const auto& vertex : mesh.vertices)
            {
                const auto p = DisplayPosition(source.origin, vertex.position);
                const auto n = vertex.normal;
                if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z) ||
                    !std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z))
                {
                    destination.vertices.resize(offset);
                    return Status::InvalidSample;
                }
                destination.vertices.push_back({p, {n.y, n.x, -n.z}});
            }
            for (const auto index : mesh.indices)
                destination.indices.push_back(offset + index);
            return Status::Ok;
        }
    }

    // Static authoring demo. Two neighboring equal-resolution tiles are baked
    // into one ordinary scene mesh for the existing save/prefab/undo path.
    // This is not a streamed planet, floating origin, or a coordinate system for play.
    [[nodiscard]] inline FieldSurface::Status Build(FieldSurface::Mesh& out)
    {
        using Status = FieldSurface::Status;
        out = {};
        FieldSurface::Mesh result;
        constexpr PlanetField::Planet planet{Detail::Radius, PlanetRelief::MaxHeightMetres, 23, 0};
        constexpr FieldSurface::Limits limits{
            Detail::Cells * Detail::Cells * Detail::Cells, Detail::PerTileTriangles, Detail::PerTileTriangles};
        const auto height = [](Vec3 direction, std::uint32_t seed)
        {
            return PlanetField::Elevation{PlanetRelief::EarthLike(direction, seed), 0};
        };

        for (int y = -1; y <= 0; ++y)
        {
            PlanetPatch::Result tile;
            // Include the full relief shell at this latitude on the +X side, with
            // Z centered and the seam at Y=0 in the common planetary lattice.
            const PlanetPatch::Request request{{388, y, 0}, Detail::Cells, 0, Detail::Spacing, {14, 0, -16}};
            const auto status = PlanetPatch::Build(planet, request, height, tile, limits);
            switch (status)
            {
            case PlanetPatch::Status::Ok: break;
            case PlanetPatch::Status::InvalidRequest: return Status::InvalidGrid;
            case PlanetPatch::Status::LimitExceeded: return Status::LimitExceeded;
            default: return Status::InvalidSample; // The fixed bounds must contain both surfaces.
            }
            const auto append = Detail::Append(result, tile);
            if (append != Status::Ok)
                return append;
        }
        out = std::move(result);
        return Status::Ok;
    }
}
