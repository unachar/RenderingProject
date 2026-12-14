// g++ -std=c++20 -O2 -ffp-contract=off -Wall -Wextra -Werror tools/curl_scalar_test.cpp -o /tmp/curl-test
// /tmp/curl-test
#include "../source/procedural/noise.h"
#include <bit>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <random>

namespace
{
    using namespace ProcStudio;
    int checks = 0;

    void CheckBits(float actual, float expected, const char* name, float x, float y, float z, uint32_t seed, int period)
    {
        ++checks;
        if (std::bit_cast<uint32_t>(actual) != std::bit_cast<uint32_t>(expected))
        {
            std::fprintf(stderr, "%s: (%a, %a, %a) seed=%u period=%d: %a != %a\n",
                         name, x, y, z, seed, period, actual, expected);
            std::exit(1);
        }
    }

    void Check(float x, float y, float z, uint32_t seed, int period)
    {
        const float expected = NoiseDetail::CurlVector(x, y, z, seed, period)[2];
        CheckBits(NoiseDetail::CurlZ(x, y, z, seed, period), expected, "CurlZ", x, y, z, seed, period);
        CheckBits(BasisNoise(Basis::Curl, x, y, z, seed, period), expected / (1.0f + std::fabs(expected)),
                  "Curl basis", x, y, z, seed, period);
    }
}

int main()
{
    // The gradient order is part of an authored seed's output. The derivative lookup
    // must keep the same 12 vectors as the scalar Perlin gradient.
    for (uint32_t h : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 9u, 10u, 11u, 23u, 0xffffffffu})
    {
        const auto g = NoiseDetail::GradientVector(h);
        for (size_t axis = 0; axis < g.size(); ++axis)
        {
            const float x = axis == 0 ? 1.0f : 0.0f;
            const float y = axis == 1 ? 1.0f : 0.0f;
            const float z = axis == 2 ? 1.0f : 0.0f;
            CheckBits(g[axis], NoiseDetail::GradientDot(h, x, y, z) + 0.0f, "gradient", x, y, z, h, 12);
        }
    }

    std::mt19937 rng(1337);
    auto coordinate = [&] { return static_cast<float>(rng() % 262144u) / 1024.0f - 128.0f; };
    constexpr float infinity = std::numeric_limits<float>::infinity();
    for (int period : {0, 1, 2, 3, 7, 64, 257})
    {
        for (int i = 0; i < 4096; ++i)
        {
            const float x = coordinate(), y = coordinate(), z = coordinate();
            const float boundary = std::floor(z);
            const uint32_t seed = rng();
            Check(x, y, z, seed, period);
            for (float edge : {std::nextafter(boundary, -infinity), boundary, std::nextafter(boundary, infinity)})
            {
                Check(edge, x, y, seed, period);
                Check(y, edge, x, seed, period);
                Check(x, y, edge, seed, period);
            }

            if (period > 0)
            {
                // Float multiples of 1/1024 are exactly representable on both sides
                // of these shifts, so tile periodicity should hold bit-for-bit.
                const float step = static_cast<float>(period);
                const float value = NoiseDetail::CurlZ(x, y, z, seed, period);
                CheckBits(NoiseDetail::CurlZ(x - step, y, z, seed, period), value, "tile x", x, y, z, seed, period);
                CheckBits(NoiseDetail::CurlZ(x, y + step, z, seed, period), value, "tile y", x, y, z, seed, period);
                CheckBits(NoiseDetail::CurlZ(x, y, z - step, seed, period), value, "tile z", x, y, z, seed, period);
            }
        }
        constexpr float minInt = -2147483648.0f;
        const float maxFloatCell = std::nextafter(2147483648.0f, 0.0f);
        for (float edge : {0.0f, -0.0f, std::nextafter(0.0f, -infinity), std::nextafter(0.0f, infinity),
                           minInt, maxFloatCell, -0x1p24f, 0x1p24f, -0x1p23f, 0x1p23f})
        {
            for (uint32_t seed : {0u, 1337u, 0x80000000u, 0xffffffffu})
            {
                Check(edge, edge, edge, seed, period);
                Check(edge, -0.75f, 0.875f, seed, period);
                Check(0.75f, edge, -0.875f, seed, period);
                Check(-0.75f, 0.875f, edge, seed, period);
            }
        }
    }
    std::printf("Curl: %d bitwise component, basis, and periodicity checks passed\n", checks);
}
