// cl /nologo /std:c++20 /EHsc /W4 tools/sampler_feedback_requests_test.cpp
#include "../source/assets/samplerfeedbackrequests.h"
#include <array>
#include <cassert>
#include <cstdio>

int main()
{
    using namespace SamplerFeedback;
    std::array<uint8_t, 32> map;
    std::array<Tile, 8> tiles{};
    map.fill(0xff);
    assert(PlanTiles(map, 8, 4, 2, tiles) == 0);
    map[0] = 2; // The pinned tail never consumes a slot.
    map[1] = 0;
    map[8] = 0; // Shares a parent with the previous request.
    map[31] = 1; // Last texel in a rectangular map.
    assert(PlanTiles(map, 8, 4, 2, tiles) == 4);
    assert((tiles[0] == Tile{1, 0, 0}));
    assert((tiles[1] == Tile{1, 3, 1}));
    assert((tiles[2] == Tile{0, 1, 0}));
    assert((tiles[3] == Tile{0, 0, 1}));

    // Budget truncation must never select a child before a missing parent.
    assert(PlanTiles(map, 8, 4, 2, {}) == 0);
    assert(PlanTiles(map, 8, 4, 2, std::span(tiles).first(1)) == 1);
    assert((tiles[0] == Tile{1, 0, 0}));
    auto resident = [](Tile t) { return t.mip == 1 || t.x == 1; };
    assert(PlanTiles(map, 8, 4, 2, tiles, resident) == 1);
    assert((tiles[0] == Tile{0, 0, 1}));

    // Truncated readback / unsupported layout / invalid tail: fail closed.
    assert(PlanTiles(std::span(map).first(31), 8, 4, 2, tiles) == 0);
    assert(PlanTiles(map, 7, 4, 2, tiles) == 0);
    assert(PlanTiles(map, 0, 4, 2, tiles) == 0);
    assert(PlanTiles(map, 8, 4, 0, tiles) == 0);
    assert(PlanTiles(map, 8, 4, 32, tiles) == 0);
    std::puts("PASS: sampler feedback request ordering, tail, residency, bounds");
}
