// noisebatch.h が 1 点版（noise.h）と完全に一致することと、速さを確かめる
#include "../../source/procedural/terrainnoisebatch.h"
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

    // 地形の 2D ノイズ：全方式・端数・非有限値・合成
    constexpr size_t rows = 400, columns = 259;
    using Procedural::NoiseMethod;
    std::vector<float> px(columns), row(columns);
    for (int method = 0; method <= static_cast<int>(NoiseMethod::Composite); ++method)
    {
        Procedural::NoiseSettings s;
        s.Method = static_cast<NoiseMethod>(method), s.Seed = 77, s.Octaves = 6, s.Frequency = 0.05f;
        s.LayerCount = 4;
        for (int l = 0; l < 4; ++l)
            s.Layers[l].Noise.Method = static_cast<NoiseMethod>(l == 2 ? 2 : l), s.Layers[l].Noise.Seed = 5u + l, s.Layers[l].Weight = 0.3f + l;
        double one = 0, four = 0;
        size_t different = 0;
        for (size_t r = 0; r < rows; ++r)
        {
            for (size_t i = 0; i < columns; ++i)
                px[i] = r == 7 && i == 5 ? std::nanf("") : (float(i) - 100) * (r % 3 == 0 ? 20.0f : 0.37f);
            const float yy = float(r) * 0.71f - 60;
            std::vector<float> expected(columns);
            double t = seconds();
            for (size_t i = 0; i < columns; ++i)
                expected[i] = Procedural::SampleNoise(px[i], yy, s);
            one += seconds() - t, t = seconds();
            Procedural::SampleNoiseRow(px.data(), yy, s, row.data(), columns);
            four += seconds() - t;
            different += std::memcmp(expected.data(), row.data(), columns * sizeof(float)) != 0;
        }
        if (different)
            ++failed, std::printf("FAILED terrain method %d: %zu rows differ\n", method, different);
        std::printf("terrain method %d: scalar %.1f ns, batch %.1f ns per point (%.1fx)\n", method, one / double(rows * columns) * 1e9, four / double(rows * columns) * 1e9, one / four);
    }
    return failed != 0;
}
