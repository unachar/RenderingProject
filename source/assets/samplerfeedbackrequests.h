#pragma once
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>

namespace SamplerFeedback
{
struct Tile
{
    uint32_t mip, x, y;
    bool operator==(const Tile&) const = default;
};

struct ColdStart
{
    constexpr bool operator()(Tile) const { return false; }
};

// Single power-of-two 2D resource, one feedback region per standard 64 KiB
// mip-0 tile. Width and height count *regions*, not texels. The readback
// buffer contains tightly packed R8_UINT MIN_MIP values (0xff = no demand).
// 'firstPinnedMip' cannot extend into packed mips; the caller must clamp it
// to GetResourceTiling().NumStandardMips and keep its entire tail mapped.
//
// Emit coarser ancestors first so that even a short upload budget improves
// coverage. 'resident' may also exclude pending uploads, but this list is NOT
// permission to sample a tile: publish residency only after upload completion.
template <class IsResident = ColdStart>
[[nodiscard]] inline size_t PlanTiles(std::span<const uint8_t> minMip, uint32_t width, uint32_t height,
                                      uint32_t firstPinnedMip, std::span<Tile> requests, IsResident resident = {})
{
    if (requests.empty() || !std::has_single_bit(width) || !std::has_single_bit(height) ||
        width > 4096 || height > 4096 || minMip.size() < size_t(width) * height ||
        firstPinnedMip > uint32_t(std::bit_width(width)) || firstPinnedMip > uint32_t(std::bit_width(height)))
    {
        return 0;
    }

    size_t count = 0;
    for (uint32_t level = firstPinnedMip; level > 0; --level)
    {
        const uint32_t mip = level - 1;
        const uint32_t block = 1u << mip;
        // The hardware may return a single value or fill the whole block for
        // one request. Reduce per tile, without a hash table or allocation.
        for (uint32_t y = 0; y < height; y += block)
        {
            for (uint32_t x = 0; x < width; x += block)
            {
                bool wanted = false;
                for (uint32_t row = y; row < y + block && !wanted; ++row)
                {
                    for (uint32_t col = x; col < x + block; ++col)
                    {
                        if (minMip[row * width + col] <= mip)
                        {
                            wanted = true;
                            break;
                        }
                    }
                }
                const Tile tile{mip, x >> mip, y >> mip};
                if (wanted && !resident(tile))
                {
                    requests[count++] = tile;
                    if (count == requests.size())
                    {
                        return count;
                    }
                }
            }
        }
    }
    return count;
}
} // namespace SamplerFeedback
