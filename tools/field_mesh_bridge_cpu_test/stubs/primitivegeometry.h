// CPU test double only. No buffers, graphics device, rendering, meshlets, or DXR.
#pragma once
#include <cstdint>
#include <vector>

using EntityID = std::uint32_t;
struct Vertex
{
    struct Float2 { float x, y; };
    struct Float3 { float x, y, z; };
    struct Float4 { float x, y, z, w; };
    Float3 Pos, Normal;
    Float2 Tex;
    Float4 Color;
};
static_assert(sizeof(Vertex) == 12 * sizeof(float));

struct PrimitiveGeometry
{
    inline static bool succeeds = true;
    inline static bool requestedMeshlets = false;
    inline static unsigned calls = 0;
    inline static std::vector<Vertex> captured;

    static bool UploadVertices(EntityID, const std::vector<Vertex>& v, bool buildMeshlets)
    {
        ++calls;
        requestedMeshlets = buildMeshlets;
        captured = v;
        return succeeds;
    }
};
