#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

// CPU broad phase for the optional sparse tiled-light builder. A false positive
// only reaches the original exact rectangle/category test; no light may be lost.
namespace LightGridBands
{
    using Word = std::uint32_t;
    inline constexpr Word MaxLights = 160;
    inline constexpr Word BandCount = 32;
    inline constexpr Word MaxSlots = 8;
    using Record = std::array<Word, 8>; // One LightInstanceInput on the GPU, 5 mask words + alignment.
    using Bands = std::array<Record, 2 * BandCount>;

    inline bool Clip(Record& r, Word w, Word h, Word stride)
    {
        if (r[5] >= (std::min)(r[6], (std::min)(stride, MaxSlots)) || r[0] >= w || r[1] >= h)
            return false;
        r[2] = (std::min)(r[2], w - 1);
        r[3] = (std::min)(r[3], h - 1);
        return r[0] <= r[2] && r[1] <= r[3];
    }

    template<class Input>
    bool Useful(const Input* inputs, Word n, Word w, Word h, Word budget, Word stride)
    {
        const auto tiles = std::uint64_t(w) * h;
        if (n < 48 || tiles < 1024 || budget < 3) return false;
        n = (std::min)(n, MaxLights);
        std::uint64_t area = 0;
        Word active = 0, earlyFull = 0;
        for (Word i = 0; i < n; ++i)
        {
            auto r = std::bit_cast<Record>(inputs[i]);
            if (!Clip(r, w, h, stride)) continue;
            ++active;
            const auto covered = std::uint64_t(r[2] - r[0] + 1) * (r[3] - r[1] + 1);
            if (covered == tiles && i < 16 && ++earlyFull >= (budget + 1) / 2) return false;
            area += covered;
        }
        // Many small local footprints are worth binning. The common small, dense,
        // full-screen, and fog-only grids keep the ordinary shader unchanged.
        return active >= 32 && area <= tiles * active / 4;
    }

    template<class Input>
    void Build(const Input* inputs, Word n, Word w, Word h, Word stride, Bands& out)
    {
        out = {};
        n = (std::min)(n, MaxLights);
        for (Word i = 0; i < n; ++i)
        {
            auto r = std::bit_cast<Record>(inputs[i]);
            if (!Clip(r, w, h, stride)) continue;
            const Word word = i / 32, bit = 1u << (i % 32);
            // The valid tile grid is bounded by g_kMAX_LIGHT_TILE_COUNT.
            const Word xEnd = r[2] * BandCount / w, yEnd = r[3] * BandCount / h;
            for (Word x = r[0] * BandCount / w; x <= xEnd; ++x) out[x][word] |= bit;
            for (Word y = r[1] * BandCount / h; y <= yEnd; ++y) out[BandCount + y][word] |= bit;
        }
    }
}
