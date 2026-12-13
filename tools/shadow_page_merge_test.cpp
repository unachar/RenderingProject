// g++ -std=c++20 -O2 tools/shadow_page_merge_test.cpp -o /tmp/shadow_page_merge && /tmp/shadow_page_merge --bench
#include "../source/rendering/shadowpageregions.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string_view>

namespace
{
    using ShadowPages::Region;
    using ShadowPages::Tile;
    using Tiles = std::vector<Tile>;
    using Regions = std::vector<Region>;

    // Frozen linear reference: first unused tile, grow right first and then down.
    // In particular, picking a different first pass is not a valid optimization.
    Regions Reference(const Tiles& tiles)
    {
        Regions regions;
        std::vector<bool> used(tiles.size(), false);
        for (std::size_t i = 0; i < tiles.size(); ++i)
        {
            if (used[i])
            {
                continue;
            }
            const auto& first = tiles[i];
            auto find = [&](unsigned x, unsigned y) {
                for (std::size_t j = 0; j < tiles.size(); ++j)
                {
                    if (!used[j] && tiles[j].X == first.X + x && tiles[j].Y == first.Y + y &&
                        tiles[j].LogicalX == first.LogicalX + int(x) && tiles[j].LogicalY == first.LogicalY + int(y))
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

    // The 4x4 logical window moves over a 16x16 physical atlas. A hole is a
    // cached page, not a free slot that a neighboring region may overwrite.
    Tiles Window(int x, int y, unsigned mask)
    {
        Tiles result;
        for (unsigned i = 0; i < 16; ++i)
        {
            if (mask & (1u << i))
            {
                const int u = x + int(i % 4), v = y + int(i / 4);
                result.push_back({unsigned(u) % 16, unsigned(v) % 16, u, v, 32 + i});
            }
        }
        return result;
    }

    std::size_t checked = 0;

    void Check(const Tiles& input)
    {
        const auto expected = Reference(input);
        const auto actual = ShadowPages::Merge(input);
        bool same = actual.size() == expected.size();
        for (std::size_t i = 0; same && i < expected.size(); ++i)
        {
            const auto& a = actual[i];
            const auto& e = expected[i];
            same = a.First.X == e.First.X && a.First.Y == e.First.Y && a.First.LogicalX == e.First.LogicalX &&
                   a.First.LogicalY == e.First.LogicalY && a.First.Pass == e.First.Pass && a.Width == e.Width &&
                   a.Height == e.Height;
        }
        if (!same)
        {
            std::fprintf(stderr, "Shadow page merge differs on case %zu (%zu tiles)\n", checked, input.size());
            std::exit(1);
        }
        ++checked;
    }

    using MergeFn = Regions (*)(const Tiles&);
    using Inputs = std::vector<Tiles>;

    double Time(MergeFn merge, const Inputs& inputs)
    {
        unsigned checksum = 0;
        constexpr int repeats = 200;
        const auto start = std::chrono::steady_clock::now();
        for (int i = 0; i < repeats; ++i)
        {
            for (const auto& input : inputs)
            {
                const auto result = merge(input);
                for (const auto& region : result)
                {
                    checksum += region.First.Pass + region.Width * region.Height;
                }
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        if (!checksum)
        {
            std::abort();
        }
        return std::chrono::duration<double, std::nano>(elapsed).count() / (repeats * inputs.size());
    }

    void Bench(const char* label, unsigned mask)
    {
        Inputs inputs;
        for (int y = -8; y < 8; ++y)
        {
            for (int x = -8; x < 8; ++x)
            {
                inputs.push_back(Window(x, y, mask));
            }
        }
        std::vector<double> oldTimes, newTimes;
        for (int i = -4; i < 17; ++i)
        {
            const bool reverse = (i % 2 != 0);
            const double a = Time(reverse ? ShadowPages::Merge : Reference, inputs);
            const double b = Time(reverse ? Reference : ShadowPages::Merge, inputs);
            if (i >= 0)
            {
                oldTimes.push_back(reverse ? b : a);
                newTimes.push_back(reverse ? a : b);
            }
        }
        std::sort(oldTimes.begin(), oldTimes.end());
        std::sort(newTimes.begin(), newTimes.end());
        std::printf("%-14s median ns/merge: old %.1f new %.1f\n", label, oldTimes[8], newTimes[8]);
    }
}

int main(int argc, char** argv)
{
    for (unsigned mask = 0; mask < 65536; ++mask)
    {
        Check(Window(-8, -10, mask));
        Check(Window(-1, 5, mask));
        Check(Window(-5, 14, mask));
        Check(Window(14, -3, mask));
    }
    Check({{1, 2, -15, 2, 1}, {1, 2, -15, 2, 2}, {2, 2, -14, 2, 3}, {2, 2, -14, 2, 4},
           {3, 2, -13, 2, 5}, {3, 2, -13, 2, 6}});
    Check({{0, 0, 0, 0, 1}, {1, 0, 17, 0, 2}, {0, 1, 0, 17, 3}, {1, 1, 1, 1, 4}, {2, 1, 2, 1, 5}});
    std::mt19937 rng(491);
    for (int i = 0; i < 4096; ++i)
    {
        auto input = Window(int(rng() % 64) - 32, int(rng() % 64) - 32, rng());
        std::shuffle(input.begin(), input.end(), rng);
        Check(input);
        // Larger, duplicated and colliding coordinates aren't generated by the current editor.
        // They still have a well-defined first-unused order in the public helper.
        const unsigned extras = rng() % 40;
        for (unsigned j = 0; j < extras; ++j)
        {
            const int u = int(rng() % 10) - 5, v = int(rng() % 10) - 5;
            input.push_back({unsigned(u) % 16, unsigned(v) % 16, u, v, 68 + j});
        }
        Check(input);
    }
    std::printf("Shadow page regions: %zu cases match, including order and pass.\n", checked);
    if (argc > 1 && std::string_view(argv[1]) == "--bench")
    {
        Bench("single", 0x0001);
        Bench("edge", 0x1111);
        Bench("five", 0x8423);
        Bench("checkerboard", 0xa5a5);
        Bench("dense", 0xffff);
    }
}
