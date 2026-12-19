#pragma once

#include "fieldmeshbridge.h"
#include "planetpatchpreview.h"
#include "planetpatchstream.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

namespace UnifiedField::PlanetLiveDemo
{
    // Finite, editor-only view of a single planet cap. One 32³ chunk of
    // 1024 m cells is 8 display-world units along each horizontal axis.
    inline constexpr unsigned Cells = 32;
    inline constexpr double Spacing = 1024.0;
    inline constexpr double TileWidth = Cells * Spacing / PlanetPatchPreview::MetresPerWorldUnit;
    inline constexpr int WindowLimit = 4;
    inline constexpr double Hysteresis = 0.55;
    using Window = std::pair<int, int>;

    inline std::optional<Window> Select(double cameraX, double cameraZ, std::optional<Window> previous)
    {
        const double x = cameraX / TileWidth;
        const double z = -cameraZ / TileWidth;
        if (!std::isfinite(x) || !std::isfinite(z) ||
            std::abs(x) > WindowLimit + 0.5 || std::abs(z) > WindowLimit + 0.5)
            return {};
        const auto axis = [](double coordinate, int old) {
            if (std::abs(coordinate - old) <= Hysteresis)
                return old;
            return std::clamp(static_cast<int>(std::floor(coordinate + 0.5)), -WindowLimit, WindowLimit);
        };
        constexpr int initial = WindowLimit + 2;
        return Window{axis(x, previous ? previous->first : initial), axis(z, previous ? previous->second : initial)};
    }

    inline PlanetPatchStream::Request Request(Window window)
    {
        constexpr double radius = 6371000.0;
        PlanetPatchStream::Request request{};
        request.planet = {radius, PlanetRelief::MaxHeightMetres, 23, 0};
        request.patch.cellsPerAxis = Cells;
        request.patch.finestSpacing = Spacing;
        if (window.first < -WindowLimit || window.first > WindowLimit ||
            window.second < -WindowLimit || window.second > WindowLimit)
            return request; // Only the finite preview cap is supported.
        // All four chunks share the same lattice and LOD0. Within this cap the
        // radial X of every possible surface lies inside the X slab of chunk 194.
        for (int z = window.second - 1; z <= window.second; ++z)
        {
            for (int y = window.first - 1; y <= window.first; ++y)
                request.chunks.push_back({194, y, z});
        }
        return request;
    }

    inline PlanetField::Elevation Height(Vec3 direction, std::uint32_t seed)
    {
        return {PlanetRelief::EarthLike(direction, seed), 0};
    }

    // Expand the entire window before there is any ECS or graphics state to roll back.
    inline bool Expand(const PlanetPatchStream::Batch& batch, std::vector<Vertex>& out)
    {
        FieldSurface::Mesh combined;
        constexpr std::size_t maxIndices = FieldMeshBridge::TriangleListByteBudget / sizeof(Vertex);
        for (const auto& patch : batch.patches)
        {
            if (patch.status != PlanetPatch::Status::Ok)
                continue; // Conservatively empty/inside patches do not contribute geometry.
            const auto& mesh = patch.result.mesh;
            if (mesh.indices.size() > maxIndices - combined.indices.size() ||
                mesh.vertices.size() > maxIndices - combined.vertices.size())
                return false;
            const auto indexBase = static_cast<std::uint32_t>(combined.vertices.size());
            for (const auto& v : mesh.vertices)
            {
                const auto p = PlanetPatchPreview::Detail::DisplayPosition(patch.result.origin, v.position);
                combined.vertices.push_back({p, {v.normal.y, v.normal.x, -v.normal.z}});
            }
            for (const auto index : mesh.indices)
            {
                if (index >= mesh.vertices.size())
                    return false;
                combined.indices.push_back(indexBase + index);
            }
        }
        return FieldMeshBridge::Expand(combined, out);
    }
}
