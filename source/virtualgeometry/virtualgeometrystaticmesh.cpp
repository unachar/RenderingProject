#include "pch.h"
#include "virtualgeometrybuilder.h"
#include "virtualgeometryvalidator.h"
#include "staticmodel.h"
#include <cmath>
#include <unordered_map>
#include <numeric>

namespace
{
    void Subdivide(std::vector<VirtualGeometryVertex>& vertices, std::vector<uint32_t>& indices)
    {
        std::unordered_map<uint64_t, uint32_t> edgeVertices;
        edgeVertices.reserve(indices.size() / 2);
        const auto midpoint = [&](uint32_t first, uint32_t second) {
            const auto lo = (std::min)(first, second), hi = (std::max)(first, second);
            const auto key = (uint64_t(lo) << 32) | hi;
            if (const auto found = edgeVertices.find(key); found != edgeVertices.end())
            {
                return found->second;
            }
            const auto& a = vertices[first];
            const auto& b = vertices[second];
            VirtualGeometryVertex vertex{};
            for (size_t i = 0; i < 3; ++i)
            {
                vertex.Position[i] = std::midpoint(a.Position[i], b.Position[i]);
                vertex.Normal[i] = std::midpoint(a.Normal[i], b.Normal[i]);
            }
            const auto length = std::hypot(vertex.Normal[0], vertex.Normal[1], vertex.Normal[2]);
            if (length > 1e-6f)
            {
                for (auto& component : vertex.Normal)
                {
                    component /= length;
                }
            }
            for (size_t i = 0; i < 2; ++i)
            {
                vertex.TexCoord[i] = std::midpoint(a.TexCoord[i], b.TexCoord[i]);
            }
            for (size_t i = 0; i < 4; ++i)
            {
                vertex.Diffuse[i] = std::midpoint(a.Diffuse[i], b.Diffuse[i]);
            }
            const auto index = static_cast<uint32_t>(vertices.size());
            vertices.push_back(vertex);
            edgeVertices.emplace(key, index);
            return index;
        };
        std::vector<uint32_t> refined;
        refined.reserve(indices.size() * 4);
        for (size_t i = 0; i < indices.size(); i += 3)
        {
            const uint32_t a = indices[i], b = indices[i + 1], c = indices[i + 2];
            const auto ab = midpoint(a, b), bc = midpoint(b, c), ca = midpoint(c, a);
            refined.insert(refined.end(), {a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca});
        }
        indices = std::move(refined);
    }
}

bool VirtualGeometryBuilder::PreSubdivide(std::vector<VirtualGeometryVertex>& vertices,
                                         std::vector<uint32_t>& indices, uint32_t levels)
{
    constexpr size_t kRefinedTriangleBudget = 262144;
    if (indices.empty() || indices.size() % 3 != 0 ||
        std::any_of(indices.begin(), indices.end(), [&](uint32_t index) { return index >= vertices.size(); }))
    {
        return false;
    }
    const auto original = indices.size();
    for (uint32_t level = 0; level < (std::min)(levels, 3u) &&
                             indices.size() / 3 <= kRefinedTriangleBudget / 4; ++level)
    {
        Subdivide(vertices, indices);
    }
    return indices.size() != original;
}

bool CanUseVirtualGeometry(const StaticMeshData& source, std::string& reason)
{
    reason.clear();
    if (source.VertexCount == 0 || source.IndexCount < 3 || source.IndexCount % 3 != 0)
    {
        reason = "VirtualGeometry requires a non-empty triangle list";
        return false;
    }
    if (source.CpuIndices.size() != source.IndexCount || source.CpuVertices.size() != source.VertexCount)
    {
        reason = "Static mesh is missing complete CPU LOD0 geometry";
        return false;
    }
    for (const auto index : source.CpuIndices)
    {
        if (index >= source.VertexCount)
        {
            reason = "Static mesh index is outside the source vertex range";
            return false;
        }
    }
    if (!std::isfinite(source.AppliedMaterialPartId))
    {
        reason = "Static mesh has a non-finite material part ID";
        return false;
    }
    return true;
}

VirtualGeometryBuildResult VirtualGeometryBuilder::Build(const StaticMeshData& source,
                                                         const VirtualGeometryBuildConfig& config, uint32_t materialId)
{
    std::string reason;
    if (!CanUseVirtualGeometry(source, reason))
    {
        VirtualGeometryBuildResult result;
        result.Error = reason;
        return result;
    }
    if (!isfinite(source.AppliedMaterialPartId))
    {
        VirtualGeometryBuildResult result;
        result.Error = "Static mesh has a non-finite material part ID";
        return result;
    }
    vector<VirtualGeometryVertex> vertices;
    try
    {
        vertices.reserve(source.CpuVertices.size());
        for (const auto& sourceVertex : source.CpuVertices)
        {
            VirtualGeometryVertex vertex;
            vertex.Position[0] = sourceVertex.Position.x;
            vertex.Position[1] = sourceVertex.Position.y;
            vertex.Position[2] = sourceVertex.Position.z;
            vertex.Normal[0] = sourceVertex.Normal.x;
            vertex.Normal[1] = sourceVertex.Normal.y;
            vertex.Normal[2] = sourceVertex.Normal.z;
            vertex.TexCoord[0] = sourceVertex.TexCoord.x;
            vertex.TexCoord[1] = sourceVertex.TexCoord.y;
            vertex.Diffuse[0] = sourceVertex.Diffuse.x;
            vertex.Diffuse[1] = sourceVertex.Diffuse.y;
            vertex.Diffuse[2] = sourceVertex.Diffuse.z;
            vertex.Diffuse[3] = sourceVertex.Diffuse.w;
            vertices.push_back(vertex);
        }
        const auto build = [&]() {
            constexpr size_t kRefinedTriangleBudget = 262144;
            if (config.PreSubdivisionLevels == 0 || source.IndexCount / 3 > kRefinedTriangleBudget / 4)
            {
                return Build(vertices, source.CpuIndices, config, materialId);
            }
            auto indices = source.CpuIndices;
            PreSubdivide(vertices, indices, config.PreSubdivisionLevels);
            return Build(vertices, indices, config, materialId);
        };
        auto result = build();
        if (result)
        {
            result.Asset.DebugName = source.MeshName;
            result.Asset.SourceMaterialPartId = source.AppliedMaterialPartId;
        }
        return result;
    }
    catch (const exception& exception)
    {
        VirtualGeometryBuildResult result;
        result.Error = exception.what();
        return result;
    }
}
