// Standalone: from a VS x64 developer prompt, compile with cl /std:c++20 /EHsc.
#include "../source/physics/colliderwire.h"
#include <array>
#include <cstdlib>
#include <iostream>

int main()
{
    using ColliderWire::Edge;
    constexpr std::array<uint32_t, 16> triangles{0, 1, 2, 2, 1, 3, 2, 2, 1, 0, 99, 3, 0, 0, 0, 1};
    const auto edges = ColliderWire::TriangleEdges(triangles, 4, 10);
    const std::vector<Edge> expected{{0, 1}, {1, 2}, {0, 2}, {1, 3}, {2, 3}};
    const auto limited = ColliderWire::TriangleEdges(triangles, 4, 2);
    if (edges != expected || limited != std::vector<Edge>{{0, 1}, {1, 2}} ||
        !ColliderWire::TriangleEdges(triangles, 4, 0).empty())
    {
        std::cerr << "Collider wire edge deduplication, validation, or limit failed.\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
