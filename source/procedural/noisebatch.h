#pragma once

// noise.h の 3D Perlin とフラクタル合成を 4 点ずつ計算する版。1 点版と 1 ビットも違わない結果を返す
// （tools/geometry_nodes/noise_batch_test.cpp で確認）。x64 で必ず使える SSE2 だけを使う。
#include "noise.h"
#include <cstddef>
#include <emmintrin.h>

namespace ProcStudio
{
    namespace NoiseBatchDetail
    {
        inline __m128i Multiply(__m128i a, __m128i b) // 32bit 乗算の下位（SSE4.1 の _mm_mullo_epi32 と同じ）
        {
            const __m128i even = _mm_mul_epu32(a, b);
            const __m128i odd = _mm_mul_epu32(_mm_srli_epi64(a, 32), _mm_srli_epi64(b, 32));
            return _mm_unpacklo_epi32(_mm_shuffle_epi32(even, _MM_SHUFFLE(0, 0, 2, 0)),
                                      _mm_shuffle_epi32(odd, _MM_SHUFFLE(0, 0, 2, 0)));
        }

        inline __m128i Constant(uint32_t v)
        {
            return _mm_set1_epi32(static_cast<int>(v));
        }

        inline __m128i Hash(__m128i v)
        {
            v = _mm_xor_si128(v, _mm_srli_epi32(v, 16));
            v = Multiply(v, Constant(0x7feb352du));
            v = _mm_xor_si128(v, _mm_srli_epi32(v, 15));
            v = Multiply(v, Constant(0x846ca68bu));
            return _mm_xor_si128(v, _mm_srli_epi32(v, 16));
        }

        inline __m128i Modulo12(__m128i h) // h - 12 * floor(h / 12)。商は逆数の乗算で求める
        {
            const __m128i reciprocal = Constant(0xaaaaaaabu);
            const __m128i even = _mm_srli_epi64(_mm_mul_epu32(h, reciprocal), 35);
            const __m128i odd = _mm_srli_epi64(_mm_mul_epu32(_mm_srli_epi64(h, 32), reciprocal), 35);
            const __m128i quotient = _mm_or_si128(even, _mm_slli_epi64(odd, 32));
            return _mm_sub_epi32(h, _mm_add_epi32(_mm_slli_epi32(quotient, 3), _mm_slli_epi32(quotient, 2)));
        }

        inline __m128 Select(__m128 mask, __m128 whenSet, __m128 otherwise)
        {
            return _mm_or_ps(_mm_and_ps(mask, whenSet), _mm_andnot_ps(mask, otherwise));
        }

        inline __m128 Gradient(__m128i h, __m128 x, __m128 y, __m128 z)
        {
            const __m128i k = Modulo12(h);
            const __m128 a = Select(_mm_castsi128_ps(_mm_cmplt_epi32(k, _mm_set1_epi32(8))), x, y);
            const __m128 b = Select(_mm_castsi128_ps(_mm_cmplt_epi32(k, _mm_set1_epi32(4))), y, z);
            const __m128 signA = _mm_castsi128_ps(_mm_slli_epi32(k, 31));
            const __m128 signB = _mm_castsi128_ps(_mm_slli_epi32(_mm_srli_epi32(k, 1), 31));
            return _mm_add_ps(_mm_xor_ps(a, signA), _mm_xor_ps(b, signB));
        }

        inline __m128 Lerp(__m128 a, __m128 b, __m128 t)
        {
            return _mm_add_ps(a, _mm_mul_ps(_mm_sub_ps(b, a), t));
        }

        inline __m128 Fade(__m128 t)
        {
            const __m128 inner = _mm_add_ps(
                _mm_mul_ps(t, _mm_sub_ps(_mm_mul_ps(t, _mm_set1_ps(6.0f)), _mm_set1_ps(15.0f))), _mm_set1_ps(10.0f));
            return _mm_mul_ps(_mm_mul_ps(_mm_mul_ps(t, t), t), inner);
        }

        inline __m128i Floor(__m128 v)
        {
            const __m128i truncated = _mm_cvttps_epi32(v);
            const __m128i larger = _mm_castps_si128(_mm_cmpgt_ps(_mm_cvtepi32_ps(truncated), v));
            return _mm_add_epi32(truncated, larger); // larger は -1 か 0
        }

        inline __m128 Perlin(__m128 x, __m128 y, __m128 z, uint32_t seed)
        {
            const __m128i ix = Floor(x), iy = Floor(y), iz = Floor(z);
            const __m128 one = _mm_set1_ps(1.0f);
            const __m128 fx = _mm_sub_ps(x, _mm_cvtepi32_ps(ix)), fy = _mm_sub_ps(y, _mm_cvtepi32_ps(iy)),
                         fz = _mm_sub_ps(z, _mm_cvtepi32_ps(iz));
            const __m128 u = Fade(fx), v = Fade(fy), w = Fade(fz);
            const __m128 gx = _mm_sub_ps(fx, one), gy = _mm_sub_ps(fy, one), gz = _mm_sub_ps(fz, one);
            const __m128i kx = Constant(0x8da6b343u), ky = Constant(0xd8163841u), kz = Constant(0xcb1ab31fu);
            const __m128i mx0 = Multiply(ix, kx), mx1 = _mm_add_epi32(mx0, kx);
            const __m128i my0 = Multiply(iy, ky), my1 = _mm_add_epi32(my0, ky);
            const __m128i mz0 = Multiply(iz, kz), mz1 = _mm_add_epi32(mz0, kz);
            const __m128i s = Constant(seed);
            const auto slice = [&](__m128i mz, __m128 dz) {
                const __m128i hz = Hash(_mm_xor_si128(mz, s));
                const __m128i h0 = Hash(_mm_xor_si128(my0, hz)), h1 = Hash(_mm_xor_si128(my1, hz));
                const __m128 c00 = Gradient(Hash(_mm_xor_si128(mx0, h0)), fx, fy, dz);
                const __m128 c10 = Gradient(Hash(_mm_xor_si128(mx1, h0)), gx, fy, dz);
                const __m128 c01 = Gradient(Hash(_mm_xor_si128(mx0, h1)), fx, gy, dz);
                const __m128 c11 = Gradient(Hash(_mm_xor_si128(mx1, h1)), gx, gy, dz);
                return Lerp(Lerp(c00, c10, u), Lerp(c01, c11, u), v);
            };
            __m128 value = slice(mz0, fz);
            if (_mm_movemask_ps(_mm_cmpneq_ps(w, _mm_setzero_ps())) != 0)
            {
                value = Lerp(value, slice(mz1, gz), w);
            }
            value = _mm_mul_ps(value, _mm_set1_ps(0.95f));
            return _mm_min_ps(_mm_max_ps(value, _mm_set1_ps(-1.0f)), one);
        }
    }

    // out[i] = BasisNoise(Basis::Perlin, x[i], y[i], z[i], seed, 0)
    inline void PerlinBatch(const float* x, const float* y, const float* z, uint32_t seed, float* out, size_t count)
    {
        size_t i = 0;
        for (; i + 4 <= count; i += 4)
        {
            _mm_storeu_ps(out + i, NoiseBatchDetail::Perlin(_mm_loadu_ps(x + i), _mm_loadu_ps(y + i),
                                                            _mm_loadu_ps(z + i), seed));
        }
        for (; i < count; ++i)
        {
            out[i] = NoiseDetail::Perlin(x[i], y[i], z[i], seed, 0);
        }
    }

    // out[i] = FractalNoiseUnclamped(params, x[i], y[i], z[i], false)
    inline void FractalNoiseBatch(const NoiseParams& params, const float* x, const float* y, const float* z, float* out,
                                  size_t count)
    {
        constexpr size_t kChunk = 256;
        const bool simple = params.Fractal == FractalType::FBm || params.Fractal == FractalType::Ridged ||
                            params.Fractal == FractalType::Billow || params.Fractal == FractalType::Turbulence ||
                            params.Fractal == FractalType::HybridMultifractal;
        if (params.BasisType != Basis::Perlin || !simple)
        {
            for (size_t i = 0; i < count; ++i)
            {
                out[i] = FractalNoiseUnclamped(params, x[i], y[i], z[i], false);
            }
            return;
        }
        for (size_t first = 0; first < count; first += kChunk)
        {
            const size_t n = (std::min)(kChunk, count - first);
            float px[kChunk], py[kChunk], pz[kChunk], value[kChunk], weight[kChunk];
            float* const sum = out + first;
            for (size_t i = 0; i < n; ++i)
            {
                sum[i] = 0.0f;
                weight[i] = 1.0f;
            }
            float frequency = (std::max)(params.Frequency, 0.001f);
            float amplitude = 1.0f;
            float norm = 0.0f;
            const int octaves = std::clamp(params.Octaves, 1, 12);
            for (int o = 0; o < octaves; ++o)
            {
                for (size_t i = 0; i < n; ++i)
                {
                    px[i] = x[first + i] * frequency;
                    py[i] = y[first + i] * frequency;
                    pz[i] = z[first + i] * frequency;
                }
                PerlinBatch(px, py, pz, NoiseDetail::Hash(params.Seed + static_cast<uint32_t>(o) * 1013u), value, n);
                for (size_t i = 0; i < n; ++i)
                {
                    float s = value[i];
                    switch (params.Fractal)
                    {
                        case FractalType::Ridged:
                            s = params.RidgeOffset - std::fabs(s);
                            s *= s * weight[i];
                            weight[i] = NoiseDetail::Saturate(s * 2);
                            sum[i] += s * amplitude;
                            break;
                        case FractalType::Billow:
                            sum[i] += (std::fabs(s) * 2 - 1) * amplitude;
                            break;
                        case FractalType::Turbulence:
                            sum[i] += std::fabs(s) * amplitude;
                            break;
                        case FractalType::HybridMultifractal: {
                            const float signal = (s + params.RidgeOffset * 0.7f) * amplitude;
                            sum[i] += o == 0 ? signal : signal * (std::min)(weight[i], 1.0f);
                            weight[i] = (std::min)(weight[i] * signal * 2, 1.0f);
                            break;
                        }
                        default:
                            sum[i] += s * amplitude;
                            break;
                    }
                }
                norm += amplitude;
                amplitude *= params.Gain;
                frequency *= params.Lacunarity;
            }
            const float divisor = (std::max)(norm, 1e-5f);
            for (size_t i = 0; i < n; ++i)
            {
                const float v = sum[i] / divisor;
                switch (params.Fractal)
                {
                    case FractalType::Ridged:
                        sum[i] = v / (std::max)(params.RidgeOffset * params.RidgeOffset, 0.25f);
                        break;
                    case FractalType::Turbulence:
                        sum[i] = v * 1.6f;
                        break;
                    case FractalType::HybridMultifractal:
                        sum[i] = v * 0.8f;
                        break;
                    default:
                        sum[i] = v * 0.8f + 0.5f;
                        break;
                }
            }
        }
    }
}
