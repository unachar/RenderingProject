#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <unordered_set>
#include <vector>

namespace ColliderWire
{
    struct Edge
    {
        uint32_t A;
        uint32_t B;
        bool operator==(const Edge&) const = default;
    };

    class EdgeCollector
    {
        std::unordered_set<uint64_t> m_Seen;
        std::vector<Edge>& m_Edges;

      public:
        explicit EdgeCollector(std::vector<Edge>& edges) : m_Edges(edges) {}

        void Add(uint32_t a, uint32_t b)
        {
            if (a == b)
                return;
            if (a > b)
                std::swap(a, b);
            const uint64_t key = (static_cast<uint64_t>(a) << 32) | b;
            if (m_Seen.insert(key).second)
                m_Edges.push_back({a, b});
        }
    };

    inline std::vector<Edge> TriangleEdges(std::span<const uint32_t> indices, size_t vertexCount, size_t limit)
    {
        std::vector<Edge> edges;
        EdgeCollector collector(edges);
        for (size_t i = 0; i + 2 < indices.size() && edges.size() < limit; i += 3)
        {
            const auto a = indices[i];
            const auto b = indices[i + 1];
            const auto c = indices[i + 2];
            if (a >= vertexCount || b >= vertexCount || c >= vertexCount || a == b || b == c || c == a)
                continue;
            collector.Add(a, b);
            if (edges.size() < limit)
                collector.Add(b, c);
            if (edges.size() < limit)
                collector.Add(c, a);
        }
        return edges;
    }
}
