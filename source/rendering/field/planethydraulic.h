#pragma once

#include "planeterosion.h"
#include "terrainhydraulic.h"

#include <new>

namespace UnifiedField::PlanetHydraulic
{
    inline constexpr std::uint32_t MaxPaddedAxis = 256, MaxLifetime = 32, MaxDroplets = 8192;
    inline constexpr std::uint64_t MaxWork = std::uint64_t(MaxLifetime) * MaxDroplets;
    static_assert(std::uint64_t(MaxPaddedAxis)*MaxPaddedAxis*3*sizeof(double) <= 2u*1024u*1024u);

    struct Settings
    {
        double density = 0.38;
        std::uint32_t lifetime = 24;
        double inertia = .05, erosionRate = .3, depositionRate = .3, evaporation = .02;
        double sedimentCapacity = 4.0;
        double maxDeltaMetres = 800.0;
    };

    enum class Status { Ok, InvalidInput, InvalidSample, LimitExceeded };
    struct Result
    {
        std::vector<double> deltaMetres; // Only the crop, in row-major order.
        std::uint32_t droplets = 0;
        std::uint64_t steps = 0;
        // Diagnostics for the complete padded solve, before cropping/blending.
        // These sum height samples; they are not an actual water/volume model.
        double summedHeightChangeMetres = 0.0;
        double exportedHeightMetres = 0.0;
    };

    [[nodiscard]] inline std::int64_t Halo(const Settings& settings) noexcept
    {
        return settings.density > 0.0 && settings.erosionRate > 0.0 ? std::int64_t(settings.lifetime) + 2 : 0;
    }

    namespace Detail
    {
        // Deterministic integer stream keyed by the canonical region, never a mesh tile.
        inline std::uint64_t Mix(std::uint64_t z) noexcept
        {
            z = (z ^ (z >> 30u)) * 0xbf58476d1ce4e5b9ULL;
            z = (z ^ (z >> 27u)) * 0x94d049bb133111ebULL;
            return z ^ (z >> 31u);
        }
    }

    // Halo covers one droplet and its bilinear support, not the transitive
    // influence of sequential drops. Overlapping independent calls need NOT
    // match; neighbors must share the resulting immutable regional cache.
    template<class Sample>
    Status Bake(const PlanetErosion::Patch& patch, const Settings& settings, std::uint32_t seed,
                Sample&& sample, Result& out)
    {
        if (patch.width < 2 || patch.depth < 2 || settings.lifetime == 0)
            return Status::InvalidInput;
        if (settings.lifetime > MaxLifetime)
            return Status::LimitExceeded;
        const auto unit = [](double n) { return n >= 0.0 && n <= 1.0; };
        if (!(patch.spacingMetres >= 1.0 && patch.spacingMetres <= 65536.0) ||
            !unit(settings.density) || !unit(settings.inertia) || !unit(settings.erosionRate) ||
            !unit(settings.depositionRate) || !unit(settings.evaporation) ||
            !(settings.sedimentCapacity >= 0.0 && settings.sedimentCapacity <= 32.0) ||
            !(settings.maxDeltaMetres > 0.0 && settings.maxDeltaMetres <= 4000.0))
            return Status::InvalidInput;

        const auto halo = Halo(settings);
        if (patch.width > MaxPaddedAxis - 2 * halo || patch.depth > MaxPaddedAxis - 2 * halo)
            return Status::LimitExceeded;
        constexpr auto minKey = (std::numeric_limits<std::int64_t>::min)();
        constexpr auto maxKey = (std::numeric_limits<std::int64_t>::max)();
        if (patch.x < minKey + halo || patch.x > maxKey - halo - (patch.width - 1u) ||
            patch.z < minKey + halo || patch.z > maxKey - halo - (patch.depth - 1u))
            return Status::InvalidInput;
        const auto width = static_cast<std::uint32_t>(patch.width + 2 * halo);
        const auto depth = static_cast<std::uint32_t>(patch.depth + 2 * halo);
        const auto count = static_cast<std::size_t>(width) * depth;
        const auto droplets = halo ? static_cast<std::uint32_t>(settings.density * count) : 0;
        if (droplets > MaxDroplets || std::uint64_t(droplets)*settings.lifetime > MaxWork)
            return Status::LimitExceeded;

        try
        {
            Result result;
            std::vector<double> raw(count);
            for (std::uint32_t z = 0; z < depth; ++z)
                for (std::uint32_t x = 0; x < width; ++x)
                {
                    const double h = sample(patch.x - halo + x, patch.z - halo + z);
                    if (!std::isfinite(h) || std::abs(h) > 1e6)
                        return Status::InvalidSample;
                    raw[static_cast<std::size_t>(z)*width + x] = h;
                }
            result.droplets = droplets;
            result.deltaMetres.resize(static_cast<std::size_t>(patch.width) * patch.depth);
            if (droplets)
            {
                auto heights = raw;
                auto state = Detail::Mix(seed ^ Detail::Mix(static_cast<std::uint64_t>(patch.x)) ^
                    Detail::Mix(static_cast<std::uint64_t>(patch.z) + 0x8e4912b1ULL) ^
                    (std::uint64_t(patch.width) << 32u | patch.depth));
                auto next = [&] {
                    state += 0x9e3779b97f4a7c15ULL;
                    return static_cast<double>(Detail::Mix(state) >> 11u) * 0x1p-53;
                };
                const TerrainHydraulic::Parameters<double> params{settings.inertia,settings.erosionRate,
                    settings.depositionRate,settings.evaporation,settings.sedimentCapacity};
                const auto transport = TerrainHydraulic::Run<true>(std::span<double>(heights),static_cast<int>(width),
                    static_cast<int>(depth),patch.spacingMetres,droplets,static_cast<int>(settings.lifetime),params,next);
                result.steps = transport.steps;
                result.exportedHeightMetres = transport.exportedHeight;
                if (!std::isfinite(result.exportedHeightMetres))
                    return Status::InvalidSample;
                long double change = 0;
                for (std::size_t i = 0; i < count; ++i)
                {
                    const double delta = heights[i] - raw[i];
                    if (!std::isfinite(delta))
                        return Status::InvalidSample;
                    if (std::abs(delta) > settings.maxDeltaMetres)
                        return Status::LimitExceeded;
                    change += delta;
                    heights[i] = delta;
                }
                result.summedHeightChangeMetres = static_cast<double>(change);
                const auto pad = static_cast<std::size_t>(halo);
                for (std::size_t z = 0; z < patch.depth; ++z)
                    std::copy_n(heights.begin() + (z + pad)*width + pad,patch.width,
                                result.deltaMetres.begin() + z*patch.width);
            }
            out = std::move(result);
            return Status::Ok;
        }
        catch (const std::bad_alloc&) { return Status::LimitExceeded; }
    }
}
