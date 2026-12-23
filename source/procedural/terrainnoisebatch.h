#pragma once

// 地形の高さに使う 2D ノイズ（noise.h の Procedural::SampleNoise）を 4 点ずつ計算する版。
// 1 点版と 1 ビットも違わない結果を返す（tools/geometry_nodes/noise_batch_test.cpp で確認）。
// 端数も 4 点に詰めて同じ経路で計算するので、隣り合う地形チャンクの境目で値がずれない。
#include "noisebatch.h"

namespace Procedural
{
    namespace TerrainNoiseBatchDetail
    {
        using namespace ProcStudio::NoiseBatchDetail; // Multiply / Constant / Hash / Select / Lerp / Fade / Floor

        inline __m128 LatticeNoise(__m128 x, __m128 y, uint32_t seed, bool useGradient)
        {
            const __m128i ix = Floor(x), iy = Floor(y);
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 fx = _mm_sub_ps(x, _mm_cvtepi32_ps(ix)), fy = _mm_sub_ps(y, _mm_cvtepi32_ps(iy));
            const __m128 gx = _mm_sub_ps(fx, one), gy = _mm_sub_ps(fy, one);
            const __m128i kx = Constant(0x9e3779b9u), ky = Constant(0x85ebca6bu), s = Constant(seed);
            const __m128i mx0 = Multiply(ix, kx), mx1 = _mm_add_epi32(mx0, kx);
            const __m128i my0 = _mm_xor_si128(Multiply(iy, ky), s);
            const __m128i my1 = _mm_xor_si128(_mm_add_epi32(Multiply(iy, ky), ky), s);
            const auto corner = [&](__m128i mx, __m128i my, __m128 dx, __m128 dy) {
                const __m128i h = ProcStudio::NoiseBatchDetail::Hash(_mm_xor_si128(mx, my));
                if (!useGradient)
                {
                    const __m128 unit = _mm_div_ps(_mm_cvtepi32_ps(_mm_srli_epi32(h, 8)), _mm_set1_ps(16777216.0f));
                    return _mm_sub_ps(_mm_mul_ps(unit, _mm_set1_ps(2.0f)), one);
                }
                // 0〜3：軸方向（±x, ±y）、4〜7：斜め（±x ±y）× 0.7071
                const __m128i k = _mm_and_si128(h, _mm_set1_epi32(7));
                const __m128 bit0 = _mm_castsi128_ps(_mm_slli_epi32(k, 31));
                const __m128 bit1 = _mm_castsi128_ps(_mm_slli_epi32(_mm_srli_epi32(k, 1), 31));
                const __m128 vertical = _mm_castsi128_ps(_mm_cmpgt_epi32(k, _mm_set1_epi32(1)));
                const __m128 axis = _mm_xor_ps(Select(vertical, dy, dx), bit0);
                const __m128 diagonal =
                    _mm_mul_ps(_mm_add_ps(_mm_xor_ps(dx, bit1), _mm_xor_ps(dy, bit0)), _mm_set1_ps(0.70710678118f));
                const __m128 isAxis = _mm_castsi128_ps(_mm_cmplt_epi32(k, _mm_set1_epi32(4)));
                return _mm_mul_ps(Select(isAxis, axis, diagonal), _mm_set1_ps(1.41421356237f));
            };
            const __m128 u = Fade(fx), v = Fade(fy);
            const __m128 c00 = corner(mx0, my0, fx, fy), c10 = corner(mx1, my0, gx, fy);
            const __m128 c01 = corner(mx0, my1, fx, gy), c11 = corner(mx1, my1, gx, gy);
            return Lerp(Lerp(c00, c10, u), Lerp(c01, c11, u), v);
        }

        inline __m128 FractalNoise(__m128 x, __m128 y, const BasicNoiseSettings& settings, bool ridged)
        {
            const int octaves = std::clamp(settings.Octaves, 1, 8);
            const float persistence = std::clamp(settings.Persistence, 0.0f, 1.0f);
            const __m128 lacunarity = _mm_set1_ps(std::clamp(settings.Lacunarity, 1.0f, 4.0f));
            const __m128 one = _mm_set1_ps(1.0f);
            __m128 total = _mm_setzero_ps();
            float amplitude = 1.0f;
            float amplitudeSum = 0.0f;
            for (int octave = 0; octave < octaves; ++octave)
            {
                __m128 sample = LatticeNoise(x, y, settings.Seed + static_cast<uint32_t>(octave) * 1013u, true);
                if (ridged)
                {
                    sample = _mm_sub_ps(one, _mm_andnot_ps(_mm_set1_ps(-0.0f), sample));
                    sample = _mm_sub_ps(_mm_mul_ps(_mm_mul_ps(sample, sample), _mm_set1_ps(2.0f)), one);
                }
                total = _mm_add_ps(total, _mm_mul_ps(sample, _mm_set1_ps(amplitude)));
                amplitudeSum += amplitude;
                amplitude *= persistence;
                x = _mm_mul_ps(x, lacunarity);
                y = _mm_mul_ps(y, lacunarity);
            }
            return _mm_div_ps(total, _mm_set1_ps(amplitudeSum));
        }

        // SampleSingleNoise の 4 点版。Worley は 1 点版を使う
        inline void SampleSingle(const float* px, const float* py, const BasicNoiseSettings& settings, float* out)
        {
            bool finite = std::isfinite(settings.Frequency);
            for (int i = 0; i < 4; ++i)
            {
                finite = finite && std::isfinite(px[i]) && std::isfinite(py[i]);
            }
            const bool batched = settings.Method == NoiseMethod::Perlin || settings.Method == NoiseMethod::Value ||
                                 settings.Method == NoiseMethod::Fractal || settings.Method == NoiseMethod::Ridged ||
                                 settings.Method == NoiseMethod::DomainWarp;
            if (!finite || !batched)
            {
                for (int i = 0; i < 4; ++i)
                {
                    out[i] = SampleSingleNoise(px[i], py[i], settings);
                }
                return;
            }
            const __m128 frequency = _mm_set1_ps(std::clamp(settings.Frequency, 0.0001f, 2.0f));
            const __m128 low = _mm_set1_ps(-10000.0f), high = _mm_set1_ps(10000.0f);
            const auto coordinate = [&](const float* p) {
                return _mm_min_ps(_mm_max_ps(_mm_mul_ps(_mm_loadu_ps(p), frequency), low), high);
            };
            __m128 x = coordinate(px), y = coordinate(py), result;
            switch (settings.Method)
            {
                case NoiseMethod::Perlin:
                    result = LatticeNoise(x, y, settings.Seed, true);
                    break;
                case NoiseMethod::Value:
                    result = LatticeNoise(x, y, settings.Seed, false);
                    break;
                case NoiseMethod::DomainWarp: {
                    const __m128 warp = _mm_set1_ps(std::clamp(settings.WarpStrength, 0.0f, 10.0f));
                    const __m128 dx = LatticeNoise(_mm_add_ps(x, _mm_set1_ps(17.3f)), _mm_add_ps(y, _mm_set1_ps(9.2f)),
                                                   settings.Seed, true);
                    const __m128 dy = LatticeNoise(_mm_sub_ps(x, _mm_set1_ps(7.1f)), _mm_add_ps(y, _mm_set1_ps(31.7f)),
                                                   settings.Seed ^ 239u, true);
                    result = FractalNoise(_mm_add_ps(x, _mm_mul_ps(dx, warp)), _mm_add_ps(y, _mm_mul_ps(dy, warp)),
                                          settings, false);
                    break;
                }
                default:
                    result = FractalNoise(x, y, settings, settings.Method == NoiseMethod::Ridged);
                    break;
            }
            _mm_storeu_ps(out, _mm_min_ps(_mm_max_ps(result, _mm_set1_ps(-1.0f)), _mm_set1_ps(1.0f)));
        }
    }

    // out[i] = SampleNoise(x[i], y, settings)
    inline void SampleNoiseRow(const float* x, float y, const NoiseSettings& settings, float* out, size_t count)
    {
        const float row[4] = {y, y, y, y};
        for (size_t first = 0; first < count; first += 4)
        {
            const size_t n = (std::min)(size_t{4}, count - first);
            float px[4], value[4];
            for (size_t i = 0; i < 4; ++i)
            {
                px[i] = x[first + (std::min)(i, n - 1)];
            }
            if (settings.Method != NoiseMethod::Composite)
            {
                TerrainNoiseBatchDetail::SampleSingle(px, row, settings, value);
            }
            else
            {
                double total[4]{};
                double weightSum = 0.0;
                const int layers = std::clamp(settings.LayerCount, 2, 5);
                for (int index = 0; index < layers; ++index)
                {
                    const auto& layer = settings.Layers[index];
                    if (!std::isfinite(layer.Weight) || layer.Weight <= 0.0f)
                    {
                        continue;
                    }
                    TerrainNoiseBatchDetail::SampleSingle(px, row, layer.Noise, value);
                    for (size_t i = 0; i < 4; ++i)
                    {
                        total[i] += value[i] * static_cast<double>(layer.Weight);
                    }
                    weightSum += layer.Weight;
                }
                for (size_t i = 0; i < 4; ++i)
                {
                    value[i] = weightSum > 0.0 ? static_cast<float>(total[i] / weightSum) : 0.0f;
                }
            }
            for (size_t i = 0; i < n; ++i)
            {
                out[first + i] = value[i];
            }
        }
    }
}
