// noisebatch.h が 1 点版（noise.h）と完全に一致することと、速さを確かめる
#include "../../source/procedural/noisebatch.h"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

int main()
{
    using namespace ProcStudio;
    constexpr size_t n = 200000;
    std::vector<float> x(n), y(n), z(n), a(n), b(n);
    for (size_t i = 0; i < n; ++i)
    {
        const auto h = [&](uint32_t s) { return (NoiseDetail::Unit(NoiseDetail::Hash(uint32_t(i) * 3 + s)) - 0.5f) * (i % 7 == 0 ? 20000.0f : 40.0f); };
        x[i] = h(0), y[i] = h(1), z[i] = i % 5 == 0 ? float(int(i % 9) - 4) : h(2); // 格子の上の点も混ぜる
    }
    const auto seconds = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
    int failed = 0;
    double scalar = 0, batch = 0;
    for (const FractalType fractal : {FractalType::FBm, FractalType::Ridged, FractalType::Billow, FractalType::Turbulence, FractalType::HybridMultifractal})
    {
        NoiseParams p;
        p.Fractal = fractal, p.Frequency = 1.37f, p.Lacunarity = 2.03f, p.Octaves = 6;
        double t = seconds();
        for (size_t i = 0; i < n; ++i)
            a[i] = FractalNoiseUnclamped(p, x[i], y[i], z[i], false);
        scalar += seconds() - t, t = seconds();
        FractalNoiseBatch(p, x.data(), y.data(), z.data(), b.data(), n);
        batch += seconds() - t;
        size_t different = 0;
        for (size_t i = 0; i < n; ++i)
            different += a[i] != b[i];
        if (different)
            ++failed, std::printf("FAILED fractal %d: %zu values differ\n", int(fractal), different);
    }
    std::printf("6 octave Perlin, %zu points: scalar %.1f ns, batch %.1f ns per point (%.1fx)\n", n, scalar / 5 / n * 1e9, batch / 5 / n * 1e9, scalar / batch);
    return failed != 0;
}
