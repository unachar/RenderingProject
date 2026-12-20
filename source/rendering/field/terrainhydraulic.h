#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

namespace TerrainHydraulic
{
    template<class Real> struct Parameters
    {
        Real inertia, erosionRate, depositionRate, evaporation, sedimentCapacity;
    };

    struct Transport
    {
        std::uint64_t steps = 0;
        double exportedHeight = 0.0; // Sum of lattice heights lost through the padded boundary, in metres.
    };

    // A sequential droplet solve over one caller-validated, row-major chart.
    // Inputs are metres, converted to cell units for transport. Next returns
    // samples in [0, 1). Legacy float callers preserve their previous terminal
    // behavior: only the planetary policy settles drops that did not escape.
    template<bool Settle, class Real, class Next>
    Transport Run(std::span<Real> heights, int width, int depth, Real cell,
                  std::size_t droplets, int lifetime, const Parameters<Real>& params, Next&& next01)
    {
        Transport result;
        const auto lerp = [](Real a, Real b, Real t) { return a + (b - a) * t; };
        const Real inertia = params.inertia, erosionRate = params.erosionRate;
        const Real depositionRate = params.depositionRate, evaporation = params.evaporation;
        const Real toCell = 1.0f / (std::max)(cell, Real(1e-5f));
        for (auto& h : heights)
        {
            h *= toCell;
        }
        const auto at = [&](int x, int z) -> Real& {
            return heights[static_cast<std::size_t>(z) * width + x];
        };
        constexpr Real kGravity = 4.0f;
        constexpr Real kMinCapacity = 0.01f;
        for (std::size_t droplet = 0; droplet < droplets; ++droplet)
        {
            Real px = next01() * (width - 1.001f);
            Real pz = next01() * (depth - 1.001f);
            Real dirX = 0;
            Real dirZ = 0;
            Real speed = 1;
            Real water = 1;
            Real sediment = 0;
            [[maybe_unused]] bool escaped = false;
            for (int step = 0; step < lifetime; ++step)
            {
                if constexpr (Settle) ++result.steps;
                const int cx = static_cast<int>(px);
                const int cz = static_cast<int>(pz);
                const Real ox = px - cx;
                const Real oz = pz - cz;
                const Real h00 = at(cx, cz), h10 = at(cx + 1, cz);
                const Real h01 = at(cx, cz + 1), h11 = at(cx + 1, cz + 1);
                const Real gx = (h10 - h00) * (1 - oz) + (h11 - h01) * oz;
                const Real gz = (h01 - h00) * (1 - ox) + (h11 - h10) * ox;
                const Real height = lerp(lerp(h00, h10, ox), lerp(h01, h11, ox), oz);
                dirX = dirX * inertia - gx * (1 - inertia);
                dirZ = dirZ * inertia - gz * (1 - inertia);
                const Real length = std::sqrt(dirX * dirX + dirZ * dirZ);
                if (length < 1e-6f)
                {
                    break;
                }
                dirX /= length;
                dirZ /= length;
                px += dirX;
                pz += dirZ;
                if (px < 0 || pz < 0 || px >= width - 1 || pz >= depth - 1)
                {
                    if constexpr (Settle) escaped = true;
                    break;
                }
                const int nx = static_cast<int>(px);
                const int nz = static_cast<int>(pz);
                const Real nox = px - nx;
                const Real noz = pz - nz;
                const Real newHeight = lerp(lerp(at(nx, nz), at(nx + 1, nz), nox),
                                             lerp(at(nx, nz + 1), at(nx + 1, nz + 1), nox), noz);
                const Real deltaHeight = newHeight - height;
                const Real capacity =
                    (std::max)(-deltaHeight * speed * water * params.sedimentCapacity, kMinCapacity);
                const Real w00 = (1 - ox) * (1 - oz), w10 = ox * (1 - oz), w01 = (1 - ox) * oz, w11 = ox * oz;
                if (sediment > capacity || deltaHeight > 0)
                {
                    // 上り坂では窪みを埋め、容量超過分は落とす。
                    const Real deposit = deltaHeight > 0 ? (std::min)(deltaHeight, sediment)
                                                          : (sediment - capacity) * depositionRate;
                    sediment -= deposit;
                    at(cx, cz) += deposit * w00;
                    at(cx + 1, cz) += deposit * w10;
                    at(cx, cz + 1) += deposit * w01;
                    at(cx + 1, cz + 1) += deposit * w11;
                }
                else
                {
                    // 下り坂の高低差以上は削らず、穴が開くのを防ぐ。
                    const Real erode = (std::min)((capacity - sediment) * erosionRate, -deltaHeight);
                    at(cx, cz) -= erode * w00;
                    at(cx + 1, cz) -= erode * w10;
                    at(cx, cz + 1) -= erode * w01;
                    at(cx + 1, cz + 1) -= erode * w11;
                    sediment += erode;
                }
                speed = std::sqrt((std::max)(Real(0), speed * speed - deltaHeight * kGravity));
                water *= 1 - evaporation;
                if (water < 0.01f)
                {
                    break;
                }
            }
            if constexpr (Settle)
            {
                if (escaped)
                    result.exportedHeight += static_cast<double>(sediment) * cell;
                else if (sediment != Real(0))
                {
                    // A stopped drop settles at its last valid position.
                    const int x = static_cast<int>(px), z = static_cast<int>(pz);
                    const Real ox = px - x, oz = pz - z;
                    at(x, z)         += sediment * ((1 - ox) * (1 - oz));
                    at(x + 1, z)     += sediment * (ox * (1 - oz));
                    at(x, z + 1)     += sediment * ((1 - ox) * oz);
                    at(x + 1, z + 1) += sediment * (ox * oz);
                }
            }
        }
        for (auto& h : heights)
        {
            h *= cell;
        }
        return result;
    }
}
