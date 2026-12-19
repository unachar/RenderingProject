// Adapter for baking one local-space field into an ordinary engine mesh.
// This is an editor operation, not a per-frame surface or streaming renderer.
#pragma once

#include "componentmanager.h"
#include "fieldsurface.h"
#include "primitivegeometry.h"
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace FieldMeshBridge
{
    // Expanded render vertices only; CPU, meshlet, scene and undo copies are additional.
    inline constexpr std::size_t TriangleListByteBudget = 8u * 1024u * 1024u;

    namespace detail
    {
        inline bool Convert(const FieldSurface::Vertex& source, Vertex& destination)
        {
            const auto& p = source.position;
            // The engine adds/subtracts extrema in float when it constructs bounds.
            constexpr double maxLocal = static_cast<double>((std::numeric_limits<float>::max)()) * 0.25;
            if (!(std::abs(p.x) <= maxLocal && std::abs(p.y) <= maxLocal && std::abs(p.z) <= maxLocal))
                return false;
            const auto& n = source.normal;
            const double length = std::hypot(n.x, n.y, n.z);
            if (!(length > 0.0) || !std::isfinite(length))
                return false;
            destination.Pos = {static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)};
            destination.Normal = {static_cast<float>(n.x / length), static_cast<float>(n.y / length),
                                  static_cast<float>(n.z / length)};
            destination.Color = {1.0f, 1.0f, 1.0f, 1.0f};
            return true;
        }
    }

    // Pure CPU conversion shared by authoring and the asynchronous terrain worker.
    // On failure, leave the caller's previously prepared data untouched.
    inline bool Expand(const FieldSurface::Mesh& surface, std::vector<Vertex>& out)
    {
        const auto count = surface.indices.size();
        if (count == 0 || count % 3 != 0 || count > TriangleListByteBudget / sizeof(Vertex))
            return false;

        std::vector<Vertex> triangles(count);
        std::size_t written = 0;
        for (std::size_t i = 0; i < count; i += 3)
        {
            if (surface.indices[i] == surface.indices[i + 1] || surface.indices[i] == surface.indices[i + 2] ||
                surface.indices[i + 1] == surface.indices[i + 2])
                return false;
            Vertex* tri = triangles.data() + written;
            for (unsigned corner = 0; corner < 3; ++corner)
            {
                const auto index = surface.indices[i + corner];
                if (index >= surface.vertices.size() || !detail::Convert(surface.vertices[index], tri[corner]))
                    return false;
            }

            // Same winding as PrimitiveGeometry::AddTriangle: cross(b-a,c-a) points outward.
            // A sample exactly at an isosurface may differ by a few double ULPs.
            // Omit only faces with precisely zero drawable area after float conversion.
            // Callers supply local coordinates, not absolute planetary positions.
            const auto& a = tri[0].Pos;
            const auto& b = tri[1].Pos;
            const auto& c = tri[2].Pos;
            const double ux = double(b.x) - a.x, uy = double(b.y) - a.y, uz = double(b.z) - a.z;
            const double vx = double(c.x) - a.x, vy = double(c.y) - a.y, vz = double(c.z) - a.z;
            const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            if (nx == 0.0 && ny == 0.0 && nz == 0.0)
                continue;

            // Use one local-space UV projection per face (including vertical cave walls).
            // Material remains ECS-owned. A unit UV is one local mesh unit.
            for (unsigned corner = 0; corner < 3; ++corner)
            {
                auto& v = tri[corner];
                if (std::abs(nx) >= std::abs(ny) && std::abs(nx) >= std::abs(nz))
                    v.Tex = {nx < 0.0 ? v.Pos.z : -v.Pos.z, -v.Pos.y};
                else if (std::abs(ny) >= std::abs(nz))
                    v.Tex = {ny < 0.0 ? -v.Pos.x : v.Pos.x, v.Pos.z};
                else
                    v.Tex = {nz < 0.0 ? -v.Pos.x : v.Pos.x, -v.Pos.y};
            }
            written += 3;
        }
        if (written == 0)
            return false;
        triangles.resize(written);

        out = std::move(triangles);
        return true;
    }

    // A fresh entity avoids mutating a previous mesh, material or primitive on a failed upload.
    // The caller owns rollback of its newly created entity if this function returns false.
    inline bool Upload(EntityID entity, const FieldSurface::Mesh& surface)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<MeshComponent>(entity))
            return false;
        const auto& target = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
        if (target.VertexBuffer || target.PrimitiveType != 0)
            return false;
        std::vector<Vertex> triangles;
        if (!Expand(surface, triangles))
            return false;

        // Keep the CPU triangle list: scene save/load, meshlets and custom mesh undo
        // all use the regular primitive path. DXR consumes the same geometry through MeshComponent.
        return PrimitiveGeometry::UploadVertices(entity, triangles, true);
    }
}
