#pragma once
#include <cstddef>
#include <vector>
#include <cstdint>

namespace ShadowPages
{
    inline bool NeedsStaticRefresh(bool cacheEnabled, bool mappingMatches, bool staticContentMatches)
    {
        return !cacheEnabled || !mappingMatches || !staticContentMatches;
    }

    inline bool UpdateDue(uint64_t frame, unsigned level)
    {
        const uint64_t period = uint64_t(1) << level;
        return frame % period == period / 2;
    }

    struct Tile
    {
        unsigned X, Y;
        int LogicalX, LogicalY;
        unsigned Pass;
    };

    struct Region
    {
        Tile First;
        unsigned Width, Height;
    };

    inline std::vector<Region> Merge(const std::vector<Tile>& tiles)
    {
        // One level currently updates a 4x4 resident window, including when it wraps in the atlas.
        // Keep both lookup and used flags on the stack for that case, without imposing a size limit.
        constexpr unsigned side = 4;
        constexpr unsigned capacity = side * side;
        unsigned char localUsed[capacity]{};
        std::vector<unsigned char> overflow;
        auto* used = localUsed;
        if (tiles.size() > capacity)
        {
            overflow.resize(tiles.size());
            used = overflow.data();
        }

        // Modulo four gives one slot per resident page. Collisions (including duplicate input)
        // fall back to first-unused search, as do tiny batches that cost less to scan.
        const auto slot = [](unsigned x, unsigned y) { return x % side + (y % side) * side; };
        unsigned char slots[capacity]{};
        bool indexed = tiles.size() > side && tiles.size() <= capacity;
        if (indexed)
        {
            for (std::size_t i = 0; i < tiles.size(); ++i)
            {
                auto& value = slots[slot(tiles[i].X, tiles[i].Y)];
                if (value != 0)
                {
                    indexed = false;
                    break;
                }
                value = static_cast<unsigned char>(i + 1); // Zero denotes an empty slot.
            }
        }

        std::vector<Region> regions;
        for (std::size_t i = 0; i < tiles.size(); ++i)
        {
            if (used[i])
            {
                continue;
            }
            const auto& first = tiles[i];
            auto find = [&](unsigned x, unsigned y) {
                // A slot is only a candidate. Never merge across a physical or logical seam.
                const auto matches = [&](std::size_t j) {
                    return !used[j] && tiles[j].X == first.X + x && tiles[j].Y == first.Y + y &&
                           tiles[j].LogicalX == std::int64_t(first.LogicalX) + x &&
                           tiles[j].LogicalY == std::int64_t(first.LogicalY) + y;
                };
                if (indexed)
                {
                    const auto value = slots[slot(first.X + x, first.Y + y)];
                    return value && matches(value - 1) ? std::size_t(value - 1) : tiles.size();
                }
                // All entries before the current seed have already been consumed.
                for (std::size_t j = i; j < tiles.size(); ++j)
                {
                    if (matches(j))
                    {
                        return j;
                    }
                }
                return tiles.size();
            };
            unsigned width = 1, height = 1;
            while (find(width, 0) != tiles.size())
            {
                ++width;
            }
            for (;; ++height)
            {
                bool complete = true;
                for (unsigned x = 0; x < width; ++x)
                {
                    if (find(x, height) == tiles.size())
                    {
                        complete = false;
                        break;
                    }
                }
                if (!complete)
                {
                    break;
                }
            }
            for (unsigned y = 0; y < height; ++y)
            {
                for (unsigned x = 0; x < width; ++x)
                {
                    used[find(x, y)] = true;
                }
            }
            regions.push_back({first, width, height});
        }
        return regions;
    }
} // 名前空間 ShadowPages
