// g++ -std=c++17 -O3 -ffp-contract=off tools/worley_nearest_test.cpp -o /tmp/worley && /tmp/worley --bench
#include "../source/procedural/noise.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string_view>

namespace
{
    using namespace ProcStudio;

    void Check(float x, float y, float z, uint32_t seed, int period)
    {
        // The unpruned two-distance search is the reference, including values hidden by saturation.
        float f1, f2;
        NoiseDetail::Worley(x, y, z, seed, period, f1, f2);
        const float nearest = NoiseDetail::WorleyDistances<false>(x, y, z, seed, period)[0];
        if (std::memcmp(&nearest, &f1, sizeof(float)) ||
            BasisNoise(Basis::Worley, x, y, z, seed, period) != NoiseDetail::Saturate(f1 * 1.2f) * 2 - 1 ||
            BasisNoise(Basis::CellEdge, x, y, z, seed, period) != NoiseDetail::Saturate((f2 - f1) * 2) * 2 - 1)
        {
            std::fprintf(stderr, "Worley mismatch: p=(%a,%a,%a), seed=%u, period=%d\n", x, y, z, seed, period);
            std::exit(1);
        }
    }

    void Benchmark(bool nearest)
    {
        // Compare identical 2D queries; timing is informational, not a pass/fail threshold.
        const auto start = std::chrono::steady_clock::now();
        double sum = 0, second = 0;
        for (int y = 0; y < 512; ++y)
        {
            for (int x = 0; x < 512; ++x)
            {
                const float u = (x + 0.5f) / 128, v = (y + 0.5f) / 128;
                float f1, f2;
                if (nearest)
                {
                    f1 = NoiseDetail::WorleyDistances<false>(u, v, 0, 1337u, 4)[0];
                }
                else
                {
                    NoiseDetail::Worley(u, v, 0, 1337u, 4, f1, f2);
                    second += f2;
                }
                sum += f1;
            }
        }
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::printf("%s: %.3f ms (F1 %.9f, F2 %.9f)\n", nearest ? "F1" : "F1/F2",
                    std::chrono::duration<double, std::milli>(elapsed).count(), sum, second);
    }
}

int main(int argc, char** argv)
{
    // Period 1 repeats a point with zero Z jitter. At z=0.5 its copies in slabs 0 and +1 tie.
    constexpr uint32_t tieSeed = 0x39a5fd82u;
    const auto h = ProcStudio::NoiseDetail::Hash3(0, 0, 0, tieSeed);
    const float x = ProcStudio::NoiseDetail::Unit(h);
    const float y = ProcStudio::NoiseDetail::Unit(ProcStudio::NoiseDetail::Hash(h ^ 0x68bc21ebu));
    float f1, f2;
    ProcStudio::NoiseDetail::Worley(x, y, 0.5f, tieSeed, 1, f1, f2);
    if (f1 != 0.5f || f2 != 0.5f)
    {
        return 1;
    }
    for (float z : {std::nextafter(0.5f, 0.0f), 0.5f, std::nextafter(0.5f, 1.0f)})
    {
        Check(x, y, z, tieSeed, 1);
    }

    std::mt19937 rng(42);
    auto coord = [&] { return static_cast<float>(rng() % 65536) / 1024 - 32; };
    for (int period : {0, 1, 2, 7, 64})
    {
        for (int i = 0; i < 2048; ++i)
        {
            const float u = coord(), v = coord(), w = coord(), boundary = std::floor(w);
            const uint32_t seed = rng();
            for (float z : {w, std::nextafter(boundary, boundary - 1), boundary, std::nextafter(boundary, boundary + 1)})
            {
                Check(u, v, z, seed, period);
            }
        }
    }
    std::puts("Worley: 40963 nearest-distance and cell-edge checks passed");
    if (argc > 1 && std::string_view(argv[1]) == "--bench")
    {
        Benchmark(false);
        Benchmark(true);
    }
}
