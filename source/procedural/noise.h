#pragma once

// CPU noise shared by terrain, deformation and Procedural Studio.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace Procedural
{
    enum class NoiseMethod
    {
        Perlin,
        Value,
        Worley,
        Fractal,
        Ridged,
        DomainWarp,
        Composite
    };

    struct BasicNoiseSettings
    {
        NoiseMethod Method = NoiseMethod::Fractal;
        uint32_t Seed = 42;
        float Frequency = 0.08f;
        int Octaves = 5;
        float Persistence = 0.5f;
        float Lacunarity = 2.0f;
        float WarpStrength = 1.5f;
    };

    struct NoiseLayer
    {
        BasicNoiseSettings Noise;
        float Weight = 1.0f;
    };

    struct NoiseSettings : BasicNoiseSettings
    {
        int LayerCount = 2;
        std::array<NoiseLayer, 5> Layers;
    };

    namespace NoiseDetail
    {
        inline uint32_t Hash(int x, int y, uint32_t seed)
        {
            uint32_t value = static_cast<uint32_t>(x) * 0x9e3779b9u;
            value ^= static_cast<uint32_t>(y) * 0x85ebca6bu;
            value ^= seed;
            value ^= value >> 16;
            value *= 0x7feb352du;
            value ^= value >> 15;
            value *= 0x846ca68bu;
            return value ^ (value >> 16);
        }

        inline float Random01(int x, int y, uint32_t seed)
        {
            return static_cast<float>(Hash(x, y, seed) >> 8) / 16777216.0f;
        }

        inline float Fade(float value)
        {
            return value * value * value * (value * (value * 6.0f - 15.0f) + 10.0f);
        }

        inline float Lerp(float first, float second, float weight)
        {
            return first + (second - first) * weight;
        }

        inline float Gradient(int x, int y, float offsetX, float offsetY, uint32_t seed)
        {
            const float diagonal = 0.70710678118f;
            switch (Hash(x, y, seed) & 7u)
            {
                case 0:
                    return offsetX;
                case 1:
                    return -offsetX;
                case 2:
                    return offsetY;
                case 3:
                    return -offsetY;
                case 4:
                    return (offsetX + offsetY) * diagonal;
                case 5:
                    return (offsetX - offsetY) * diagonal;
                case 6:
                    return (-offsetX + offsetY) * diagonal;
                default:
                    return (-offsetX - offsetY) * diagonal;
            }
        }

        inline float LatticeNoise(float x, float y, uint32_t seed, bool useGradient)
        {
            const int cellX = static_cast<int>(std::floor(x));
            const int cellY = static_cast<int>(std::floor(y));
            const float localX = x - cellX;
            const float localY = y - cellY;
            const float fadeX = Fade(localX);
            const float fadeY = Fade(localY);
            float c00 = 0.0f;
            float c10 = 0.0f;
            float c01 = 0.0f;
            float c11 = 0.0f;
            if (useGradient)
            {
                constexpr float kSqrt2 = 1.41421356237f;
                c00 = Gradient(cellX, cellY, localX, localY, seed) * kSqrt2;
                c10 = Gradient(cellX + 1, cellY, localX - 1.0f, localY, seed) * kSqrt2;
                c01 = Gradient(cellX, cellY + 1, localX, localY - 1.0f, seed) * kSqrt2;
                c11 = Gradient(cellX + 1, cellY + 1, localX - 1.0f, localY - 1.0f, seed) * kSqrt2;
            }
            else
            {
                c00 = Random01(cellX, cellY, seed) * 2.0f - 1.0f;
                c10 = Random01(cellX + 1, cellY, seed) * 2.0f - 1.0f;
                c01 = Random01(cellX, cellY + 1, seed) * 2.0f - 1.0f;
                c11 = Random01(cellX + 1, cellY + 1, seed) * 2.0f - 1.0f;
            }
            const float lower = Lerp(c00, c10, fadeX);
            const float upper = Lerp(c01, c11, fadeX);
            return Lerp(lower, upper, fadeY);
        }

        inline float CellularNoise(float x, float y, uint32_t seed)
        {
            const int cellX = static_cast<int>(std::floor(x));
            const int cellY = static_cast<int>(std::floor(y));
            const float localX = x - cellX;
            const float localY = y - cellY;
            float nearestSquared = (std::numeric_limits<float>::max)();
            const uint32_t seedY = seed ^ 0xa511e9b3u;
            for (int row = -1; row <= 1; ++row)
            {
                const int sampleY = cellY + row;
                for (int column = -1; column <= 1; ++column)
                {
                    const int sampleX = cellX + column;
                    const float deltaX = (column - localX) + Random01(sampleX, sampleY, seed);
                    const float deltaY = (row - localY) + Random01(sampleX, sampleY, seedY);
                    nearestSquared = (std::min)(nearestSquared, deltaX * deltaX + deltaY * deltaY);
                }
            }
            return 1.0f - 2.0f * std::clamp(std::sqrt(nearestSquared), 0.0f, 1.0f);
        }

        inline float FractalNoise(float x, float y, const BasicNoiseSettings& settings, bool ridged)
        {
            float total = 0.0f;
            float amplitude = 1.0f;
            float amplitudeSum = 0.0f;
            const int octaves = std::clamp(settings.Octaves, 1, 8);
            const float persistence = std::clamp(settings.Persistence, 0.0f, 1.0f);
            const float lacunarity = std::clamp(settings.Lacunarity, 1.0f, 4.0f);
            for (int octave = 0; octave < octaves; ++octave)
            {
                float sample = LatticeNoise(x, y, settings.Seed + static_cast<uint32_t>(octave) * 1013u, true);
                if (ridged)
                {
                    sample = 1.0f - std::abs(sample);
                    sample = sample * sample * 2.0f - 1.0f;
                }
                total += sample * amplitude;
                amplitudeSum += amplitude;
                amplitude *= persistence;
                x *= lacunarity;
                y *= lacunarity;
            }
            return total / amplitudeSum;
        }
    }

    inline float SampleSingleNoise(float x, float y, const BasicNoiseSettings& settings)
    {
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(settings.Frequency))
        {
            return 0.0f;
        }
        x *= std::clamp(settings.Frequency, 0.0001f, 2.0f);
        y *= std::clamp(settings.Frequency, 0.0001f, 2.0f);
        // 最大オクターブでも整数セルへの変換が定義範囲内に収まるようにする。
        x = std::clamp(x, -10000.0f, 10000.0f);
        y = std::clamp(y, -10000.0f, 10000.0f);
        float result = 0.0f;
        switch (settings.Method)
        {
            case NoiseMethod::Perlin:
                result = NoiseDetail::LatticeNoise(x, y, settings.Seed, true);
                break;
            case NoiseMethod::Value:
                result = NoiseDetail::LatticeNoise(x, y, settings.Seed, false);
                break;
            case NoiseMethod::Worley:
                result = NoiseDetail::CellularNoise(x, y, settings.Seed);
                break;
            case NoiseMethod::Fractal:
                result = NoiseDetail::FractalNoise(x, y, settings, false);
                break;
            case NoiseMethod::Ridged:
                result = NoiseDetail::FractalNoise(x, y, settings, true);
                break;
            case NoiseMethod::DomainWarp: {
                const float warp = std::clamp(settings.WarpStrength, 0.0f, 10.0f);
                const float warpedX = x + NoiseDetail::LatticeNoise(x + 17.3f, y + 9.2f, settings.Seed, true) * warp;
                const float warpedY =
                    y + NoiseDetail::LatticeNoise(x - 7.1f, y + 31.7f, settings.Seed ^ 239u, true) * warp;
                result = NoiseDetail::FractalNoise(warpedX, warpedY, settings, false);
                break;
            }
            default:
                break;
        }
        return std::clamp(result, -1.0f, 1.0f);
    }

    inline float SampleNoise(float x, float y, const NoiseSettings& settings)
    {
        if (settings.Method != NoiseMethod::Composite)
        {
            return SampleSingleNoise(x, y, settings);
        }

        double total = 0.0;
        double weightSum = 0.0;
        const int count = std::clamp(settings.LayerCount, 2, 5);
        for (int index = 0; index < count; ++index)
        {
            const auto& layer = settings.Layers[index];
            if (!std::isfinite(layer.Weight) || layer.Weight <= 0.0f)
            {
                continue;
            }
            total += SampleSingleNoise(x, y, layer.Noise) * static_cast<double>(layer.Weight);
            weightSum += layer.Weight;
        }
        return weightSum > 0.0 ? static_cast<float>(total / weightSum) : 0.0f;
    }

}

namespace ProcStudio
{
    enum class Basis
    {
        Perlin,
        Value,
        Worley,
        CellEdge, // Worleyノイズの距離差（F2 - F1）
        White,
        Simplex,
        Voronoi,
        Cell,
        Gabor,
        Wavelet,
        Curl,
        ValueGradient,
        SparseConvolution,
        Spot,
        LocalRandom,
        Chevron,
        LatticeFree,
        Phasor,
        AnisotropicGabor,
        Harmonic,
        Flow,
        Ridged, // Single-octave ridge; FractalType::Ridged is the feedback multifractal.
        Count
    };
    enum class FractalType
    {
        FBm,
        Ridged,
        Billow,
        Turbulence,
        HybridMultifractal,
        DomainWarp,
        None,
        Multifractal,
        HeterogeneousMultifractal,
        Count
    };

    struct NoiseParams
    {
        Basis BasisType = Basis::Perlin;
        FractalType Fractal = FractalType::FBm;
        uint32_t Seed = 1337;
        float Frequency = 4.0f; // テクスチャ全体のセル数。立体テクスチャではワールド空間 1 単位あたりのセル数。
        int Octaves = 5;
        float Lacunarity = 2.0f;
        float Gain = 0.5f;
        float WarpStrength = 0.6f;
        float RidgeOffset = 1.0f;
        float Direction = 0.0f;       // Radians in the XY plane for directional kernels.
        float Anisotropy = 4.0f;      // Transverse kernel compression, [1, 8].
        float KernelFrequency = 2.0f; // Oscillations per kernel radius.
        float Phase = 0.0f;           // Radians; flow rotates lattice gradients continuously.
    };

    namespace NoiseDetail
    {
        inline uint32_t Hash(uint32_t value)
        {
            value ^= value >> 16;
            value *= 0x7feb352du;
            value ^= value >> 15;
            value *= 0x846ca68bu;
            return value ^ (value >> 16);
        }

        inline uint32_t Hash3(int x, int y, int z, uint32_t seed)
        {
            return Hash(
                static_cast<uint32_t>(x) * 0x8da6b343u ^
                Hash(static_cast<uint32_t>(y) * 0xd8163841u ^ Hash(static_cast<uint32_t>(z) * 0xcb1ab31fu ^ seed)));
        }

        inline float Unit(uint32_t h)
        {
            return static_cast<float>(h >> 8) / 16777216.0f;
        }

        inline float Fade(float t)
        {
            return t * t * t * (t * (t * 6 - 15) + 10);
        }

        inline float Lerp(float a, float b, float t)
        {
            return a + (b - a) * t;
        }

        inline float Saturate(float v)
        {
            return std::clamp(v, 0.0f, 1.0f);
        }

        inline float Smooth(float a, float b, float v)
        {
            const float t = Saturate((v - a) / (std::max)(b - a, 1e-6f));
            return t * t * (3 - 2 * t);
        }

        inline int Wrap(int value, int period)
        {
            if (period <= 0)
            {
                return value;
            }
            if (static_cast<uint32_t>(value) < static_cast<uint32_t>(period))
            {
                return value;
            }
            const int remainder = value % period;
            if (remainder < 0)
            {
                return remainder + period;
            }
            return remainder;
        }

        inline std::array<float, 3> GradientVector(uint32_t h)
        {
            switch (h % 12u)
            {
                case 0u:
                    return {1.0f, 1.0f, 0.0f};
                case 1u:
                    return {-1.0f, 1.0f, 0.0f};
                case 2u:
                    return {1.0f, -1.0f, 0.0f};
                case 3u:
                    return {-1.0f, -1.0f, 0.0f};
                case 4u:
                    return {1.0f, 0.0f, 1.0f};
                case 5u:
                    return {-1.0f, 0.0f, 1.0f};
                case 6u:
                    return {1.0f, 0.0f, -1.0f};
                case 7u:
                    return {-1.0f, 0.0f, -1.0f};
                case 8u:
                    return {0.0f, 1.0f, 1.0f};
                case 9u:
                    return {0.0f, -1.0f, 1.0f};
                case 10u:
                    return {0.0f, 1.0f, -1.0f};
                default:
                    return {0.0f, -1.0f, -1.0f};
            }
        }

        inline float GradientDot(uint32_t h, float x, float y, float z)
        {
            // 立方体の辺方向に沿う 12 個の勾配
            switch (h % 12u)
            {
                case 0:
                    return x + y;
                case 1:
                    return -x + y;
                case 2:
                    return x - y;
                case 3:
                    return -x - y;
                case 4:
                    return x + z;
                case 5:
                    return -x + z;
                case 6:
                    return x - z;
                case 7:
                    return -x - z;
                case 8:
                    return y + z;
                case 9:
                    return -y + z;
                case 10:
                    return y - z;
                default:
                    return -y - z;
            }
        }

        inline float Perlin(float x, float y, float z, uint32_t seed, int period)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float fx = x - ix;
            const float fy = y - iy;
            const float fz = z - iz;
            const float u = Fade(fx);
            const float v = Fade(fy);
            const float w = Fade(fz);

            const int x0 = Wrap(ix, period);
            const int y0 = Wrap(iy, period);
            const int z0 = Wrap(iz, period);
            int x1 = x0 + 1;
            int y1 = y0 + 1;
            int z1 = z0 + 1;
            if (period > 0)
            {
                if (x1 >= period)
                {
                    x1 = 0;
                }
                if (y1 >= period)
                {
                    y1 = 0;
                }
                if (z1 >= period)
                {
                    z1 = 0;
                }
            }

            const uint32_t mx0 = static_cast<uint32_t>(x0) * 0x8da6b343u;
            const uint32_t mx1 = static_cast<uint32_t>(x1) * 0x8da6b343u;
            const uint32_t my0 = static_cast<uint32_t>(y0) * 0xd8163841u;
            const uint32_t my1 = static_cast<uint32_t>(y1) * 0xd8163841u;

            const uint32_t hz0 = Hash(static_cast<uint32_t>(z0) * 0xcb1ab31fu ^ seed);
            const uint32_t hy00 = Hash(my0 ^ hz0);
            const uint32_t hy10 = Hash(my1 ^ hz0);

            const float c000 = GradientDot(Hash(mx0 ^ hy00), fx, fy, fz);
            const float c100 = GradientDot(Hash(mx1 ^ hy00), fx - 1.0f, fy, fz);
            const float c010 = GradientDot(Hash(mx0 ^ hy10), fx, fy - 1.0f, fz);
            const float c110 = GradientDot(Hash(mx1 ^ hy10), fx - 1.0f, fy - 1.0f, fz);
            const float slice0 = Lerp(Lerp(c000, c100, u), Lerp(c010, c110, u), v);
            // 2D 評価（fz == 0）では z+1 面の重みが 0 のため計算を省く。
            if (w == 0.0f)
            {
                return std::clamp(slice0 * 0.95f, -1.0f, 1.0f);
            }

            const uint32_t hz1 = Hash(static_cast<uint32_t>(z1) * 0xcb1ab31fu ^ seed);
            const uint32_t hy01 = Hash(my0 ^ hz1);
            const uint32_t hy11 = Hash(my1 ^ hz1);
            const float fz1 = fz - 1.0f;

            const float c001 = GradientDot(Hash(mx0 ^ hy01), fx, fy, fz1);
            const float c101 = GradientDot(Hash(mx1 ^ hy01), fx - 1.0f, fy, fz1);
            const float c011 = GradientDot(Hash(mx0 ^ hy11), fx, fy - 1.0f, fz1);
            const float c111 = GradientDot(Hash(mx1 ^ hy11), fx - 1.0f, fy - 1.0f, fz1);
            const float slice1 = Lerp(Lerp(c001, c101, u), Lerp(c011, c111, u), v);
            return std::clamp(Lerp(slice0, slice1, w) * 0.95f, -1.0f, 1.0f);
        }

        inline float ValueNoise(float x, float y, float z, uint32_t seed, int period)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float u = Fade(x - ix);
            const float v = Fade(y - iy);
            const float w = Fade(z - iz);

            const int x0 = Wrap(ix, period);
            const int y0 = Wrap(iy, period);
            const int z0 = Wrap(iz, period);
            int x1 = x0 + 1;
            int y1 = y0 + 1;
            int z1 = z0 + 1;
            if (period > 0)
            {
                if (x1 >= period)
                {
                    x1 = 0;
                }
                if (y1 >= period)
                {
                    y1 = 0;
                }
                if (z1 >= period)
                {
                    z1 = 0;
                }
            }

            const uint32_t mx0 = static_cast<uint32_t>(x0) * 0x8da6b343u;
            const uint32_t mx1 = static_cast<uint32_t>(x1) * 0x8da6b343u;
            const uint32_t my0 = static_cast<uint32_t>(y0) * 0xd8163841u;
            const uint32_t my1 = static_cast<uint32_t>(y1) * 0xd8163841u;

            const uint32_t hz0 = Hash(static_cast<uint32_t>(z0) * 0xcb1ab31fu ^ seed);
            const uint32_t hy00 = Hash(my0 ^ hz0);
            const uint32_t hy10 = Hash(my1 ^ hz0);

            const float c000 = Unit(Hash(mx0 ^ hy00)) * 2.0f - 1.0f;
            const float c100 = Unit(Hash(mx1 ^ hy00)) * 2.0f - 1.0f;
            const float c010 = Unit(Hash(mx0 ^ hy10)) * 2.0f - 1.0f;
            const float c110 = Unit(Hash(mx1 ^ hy10)) * 2.0f - 1.0f;
            const float slice0 = Lerp(Lerp(c000, c100, u), Lerp(c010, c110, u), v);
            if (w == 0.0f)
            {
                return slice0;
            }

            const uint32_t hz1 = Hash(static_cast<uint32_t>(z1) * 0xcb1ab31fu ^ seed);
            const uint32_t hy01 = Hash(my0 ^ hz1);
            const uint32_t hy11 = Hash(my1 ^ hz1);

            const float c001 = Unit(Hash(mx0 ^ hy01)) * 2.0f - 1.0f;
            const float c101 = Unit(Hash(mx1 ^ hy01)) * 2.0f - 1.0f;
            const float c011 = Unit(Hash(mx0 ^ hy11)) * 2.0f - 1.0f;
            const float c111 = Unit(Hash(mx1 ^ hy11)) * 2.0f - 1.0f;
            const float slice1 = Lerp(Lerp(c001, c101, u), Lerp(c011, c111, u), v);
            return Lerp(slice0, slice1, w);
        }

        template <bool NeedSecond>
        inline std::array<float, 2> WorleyDistances(float x, float y, float z, uint32_t seed, int period)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float localX = x - ix;
            const float localY = y - iy;
            const float localZ = z - iz;
            const uint32_t mx[3] = {
                static_cast<uint32_t>(Wrap(ix - 1, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix + 1, period)) * 0x8da6b343u,
            };
            const uint32_t my[3] = {
                static_cast<uint32_t>(Wrap(iy - 1, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy + 1, period)) * 0xd8163841u,
            };
            float f1 = 1e9f;
            float f2 = 1e9f;
            for (int dz = -1; dz <= 1; ++dz)
            {
                if constexpr (!NeedSecond)
                {
                    // 周期化するのはハッシュだけ。最終面は deltaZ = (1 - localZ) + Unit(...) で、
                    // Unit は非負。下限が現在の F1² と同じでも、先に見つけた点を優先できる。
                    const float lowerZ = 1.0f - localZ;
                    if (dz == 1 && f1 <= lowerZ * lowerZ)
                    {
                        break;
                    }
                }
                const uint32_t hz = Hash(static_cast<uint32_t>(Wrap(iz + dz, period)) * 0xcb1ab31fu ^ seed);
                for (int dy = -1; dy <= 1; ++dy)
                {
                    const uint32_t hyz = Hash(my[dy + 1] ^ hz);
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const uint32_t h = Hash(mx[dx + 1] ^ hyz);
                        const float deltaX = (dx - localX) + Unit(h);
                        const float deltaY = (dy - localY) + Unit(Hash(h ^ 0x68bc21ebu));
                        const float deltaZ = (dz - localZ) + Unit(Hash(h ^ 0x02e5be93u));
                        const float d = deltaX * deltaX + deltaY * deltaY + deltaZ * deltaZ;
                        if constexpr (!NeedSecond)
                        {
                            f1 = (std::min)(f1, d);
                        }
                        else if (d < f1)
                        {
                            f2 = f1;
                            f1 = d;
                        }
                        else if (d < f2)
                        {
                            f2 = d;
                        }
                    }
                }
            }
            if constexpr (NeedSecond)
            {
                return {std::sqrt(f1), std::sqrt(f2)};
            }
            return {std::sqrt(f1), 0.0f};
        }

        inline void Worley(float x, float y, float z, uint32_t seed, int period, float& f1, float& f2)
        {
            const auto distances = WorleyDistances<true>(x, y, z, seed, period);
            f1 = distances[0];
            f2 = distances[1];
        }

        // Compact kernels share a bounded neighborhood and wrapped *hashes*, not wrapped
        // offsets: this is essential to preserve both continuity and tileability.
        inline float SimplexRaw(float x, float y, float z, uint32_t seed)
        {
            const float skew = (x + y + z) / 3.0f;
            const int i = static_cast<int>(std::floor(x + skew));
            const int j = static_cast<int>(std::floor(y + skew));
            const int k = static_cast<int>(std::floor(z + skew));
            const float unskew = (i + j + k) / 6.0f;
            const float a = x - (i - unskew), b = y - (j - unskew), c = z - (k - unskew);
            const int ix = a >= b && a >= c ? 1 : 0;
            const int iy = b > a && b >= c ? 1 : 0;
            const int iz = c > a && c > b ? 1 : 0;
            const int jx = a >= b || a >= c ? 1 : 0;
            const int jy = b > a || b >= c ? 1 : 0;
            const int jz = c > a || c > b ? 1 : 0;
            float sum = 0;
            for (int corner = 0; corner < 4; ++corner)
            {
                const int dx = corner == 0 ? 0 : (corner == 1 ? ix : (corner == 2 ? jx : 1));
                const int dy = corner == 0 ? 0 : (corner == 1 ? iy : (corner == 2 ? jy : 1));
                const int dz = corner == 0 ? 0 : (corner == 1 ? iz : (corner == 2 ? jz : 1));
                const float px = a - dx + corner / 6.0f;
                const float py = b - dy + corner / 6.0f;
                const float pz = c - dz + corner / 6.0f;
                const float t = (std::max)(0.0f, 0.6f - px * px - py * py - pz * pz);
                sum += t * t * t * t * GradientDot(Hash3(i + dx, j + dy, k + dz, seed), px, py, pz);
            }
            return std::clamp(32.0f * sum, -1.0f, 1.0f);
        }

        inline float Simplex(float x, float y, float z, uint32_t seed, int period)
        {
            if (period <= 0)
            {
                return SimplexRaw(x, y, z, seed);
            }
            // Blend translated simplex fields with quintic weights. Skewed simplex
            // lattice coordinates cannot be wrapped as Cartesian lattice cells.
            const float px = x - std::floor(x / period) * period;
            const float py = y - std::floor(y / period) * period;
            const float pz = z - std::floor(z / period) * period;
            const float u = Fade(px / period);
            const float v = Fade(py / period);
            const float w = Fade(pz / period);
            float sum = 0.0f;
            for (int dz = 0; dz < 2; ++dz)
            {
                float wz = 1.0f - w;
                if (dz != 0)
                {
                    wz = w;
                }
                if (wz == 0.0f)
                {
                    continue;
                }
                for (int dy = 0; dy < 2; ++dy)
                {
                    float wy = 1.0f - v;
                    if (dy != 0)
                    {
                        wy = v;
                    }
                    if (wy == 0.0f)
                    {
                        continue;
                    }
                    const float wyz = wy * wz;
                    for (int dx = 0; dx < 2; ++dx)
                    {
                        float wx = 1.0f - u;
                        if (dx != 0)
                        {
                            wx = u;
                        }
                        if (wx == 0.0f)
                        {
                            continue;
                        }
                        sum += SimplexRaw(px - dx * period, py - dy * period, pz - dz * period, seed) * wx * wyz;
                    }
                }
            }
            return sum;
        }

        inline float VoronoiCell(float x, float y, float z, uint32_t seed, int period)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float localX = x - ix;
            const float localY = y - iy;
            const float localZ = z - iz;
            uint32_t nearestHash = Hash3(Wrap(ix, period), Wrap(iy, period), Wrap(iz, period), seed);
            const float centerX = Unit(nearestHash) - localX;
            const float centerY = Unit(Hash(nearestHash ^ 0x68bc21ebu)) - localY;
            const float centerZ = Unit(Hash(nearestHash ^ 0x02e5be93u)) - localZ;
            float nearest = centerX * centerX + centerY * centerY + centerZ * centerZ;
            int nearestOrder = 62;
            const uint32_t mx[5] = {
                static_cast<uint32_t>(Wrap(ix - 2, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix - 1, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix + 1, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix + 2, period)) * 0x8da6b343u,
            };
            const uint32_t my[5] = {
                static_cast<uint32_t>(Wrap(iy - 2, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy - 1, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy + 1, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy + 2, period)) * 0xd8163841u,
            };
            // GPU 版と同じ境界箱の距離下界枝刈りで、5x5x5 探索の大部分のセルをスキップする。
            for (int dz = -2; dz <= 2; ++dz)
            {
                const float lowerZ = (std::max)(0.0f, (std::max)(dz - localZ, localZ - (dz + 1)));
                const float distanceZ = lowerZ * lowerZ;
                if (distanceZ > nearest + 1e-6f)
                {
                    continue;
                }
                const uint32_t zHash = Hash(static_cast<uint32_t>(Wrap(iz + dz, period)) * 0xcb1ab31fu ^ seed);
                for (int dy = -2; dy <= 2; ++dy)
                {
                    const float lowerY = (std::max)(0.0f, (std::max)(dy - localY, localY - (dy + 1)));
                    const float distanceYZ = lowerY * lowerY + distanceZ;
                    if (distanceYZ > nearest + 1e-6f)
                    {
                        continue;
                    }
                    const uint32_t yzHash = Hash(my[dy + 2] ^ zHash);
                    for (int dx = -2; dx <= 2; ++dx)
                    {
                        const float lowerX = (std::max)(0.0f, (std::max)(dx - localX, localX - (dx + 1)));
                        if (lowerX * lowerX + distanceYZ > nearest + 1e-6f)
                        {
                            continue;
                        }
                        const uint32_t h = Hash(mx[dx + 2] ^ yzHash);
                        const float a = (dx - localX) + Unit(h);
                        const float b = (dy - localY) + Unit(Hash(h ^ 0x68bc21ebu));
                        const float c = (dz - localZ) + Unit(Hash(h ^ 0x02e5be93u));
                        const float d = a * a + b * b + c * c;
                        const int order = (dz + 2) * 25 + (dy + 2) * 5 + dx + 2;
                        if (d < nearest || (d == nearest && order < nearestOrder))
                        {
                            nearest = d;
                            nearestHash = h;
                            nearestOrder = order;
                        }
                    }
                }
            }
            return Unit(Hash(nearestHash ^ 0xb5297a4du)) * 2.0f - 1.0f;
        }

        inline float Flow(float x, float y, float z, uint32_t seed, int period, float phase)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float a = x - ix;
            const float b = y - iy;
            const float c = z - iz;
            const float u = Fade(a);
            const float v = Fade(b);
            const float w = Fade(c);
            const float co = std::cos(phase);
            const float si = std::sin(phase);

            const int x0 = Wrap(ix, period);
            const int y0 = Wrap(iy, period);
            const int z0 = Wrap(iz, period);
            int x1 = x0 + 1;
            int y1 = y0 + 1;
            int z1 = z0 + 1;
            if (period > 0)
            {
                if (x1 >= period)
                {
                    x1 = 0;
                }
                if (y1 >= period)
                {
                    y1 = 0;
                }
                if (z1 >= period)
                {
                    z1 = 0;
                }
            }
            const uint32_t mx0 = static_cast<uint32_t>(x0) * 0x8da6b343u;
            const uint32_t mx1 = static_cast<uint32_t>(x1) * 0x8da6b343u;
            const uint32_t my0 = static_cast<uint32_t>(y0) * 0xd8163841u;
            const uint32_t my1 = static_cast<uint32_t>(y1) * 0xd8163841u;

            const uint32_t hz0 = Hash(static_cast<uint32_t>(z0) * 0xcb1ab31fu ^ seed);
            const uint32_t hy00 = Hash(my0 ^ hz0);
            const uint32_t hy10 = Hash(my1 ^ hz0);

            const float r00x = co * a + si * b;
            const float r00y = -si * a + co * b;
            const float r10x = co * (a - 1.0f) + si * b;
            const float r10y = -si * (a - 1.0f) + co * b;
            const float r01x = co * a + si * (b - 1.0f);
            const float r01y = -si * a + co * (b - 1.0f);
            const float r11x = co * (a - 1.0f) + si * (b - 1.0f);
            const float r11y = -si * (a - 1.0f) + co * (b - 1.0f);

            const float c000 = GradientDot(Hash(mx0 ^ hy00), r00x, r00y, c);
            const float c100 = GradientDot(Hash(mx1 ^ hy00), r10x, r10y, c);
            const float c010 = GradientDot(Hash(mx0 ^ hy10), r01x, r01y, c);
            const float c110 = GradientDot(Hash(mx1 ^ hy10), r11x, r11y, c);
            const float slice0 = Lerp(Lerp(c000, c100, u), Lerp(c010, c110, u), v);
            if (w == 0.0f)
            {
                return std::clamp(slice0 * 0.95f, -1.0f, 1.0f);
            }

            const uint32_t hz1 = Hash(static_cast<uint32_t>(z1) * 0xcb1ab31fu ^ seed);
            const uint32_t hy01 = Hash(my0 ^ hz1);
            const uint32_t hy11 = Hash(my1 ^ hz1);
            const float c1 = c - 1.0f;

            const float c001 = GradientDot(Hash(mx0 ^ hy01), r00x, r00y, c1);
            const float c101 = GradientDot(Hash(mx1 ^ hy01), r10x, r10y, c1);
            const float c011 = GradientDot(Hash(mx0 ^ hy11), r01x, r01y, c1);
            const float c111 = GradientDot(Hash(mx1 ^ hy11), r11x, r11y, c1);
            const float slice1 = Lerp(Lerp(c001, c101, u), Lerp(c011, c111, u), v);
            return std::clamp(Lerp(slice0, slice1, w) * 0.95f, -1.0f, 1.0f);
        }

        inline std::array<float, 3> PerlinDerivative(float x, float y, float z, uint32_t seed, int period)
        {
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float localX = x - ix;
            const float localY = y - iy;
            const float localZ = z - iz;
            const float fadeX = Fade(localX);
            const float fadeY = Fade(localY);
            const float fadeZ = Fade(localZ);
            const float edgeX = localX * (1.0f - localX);
            const float edgeY = localY * (1.0f - localY);
            const float edgeZ = localZ * (1.0f - localZ);
            const float slopeX = 30.0f * edgeX * edgeX;
            const float slopeY = 30.0f * edgeY * edgeY;
            const float slopeZ = 30.0f * edgeZ * edgeZ;

            const int x0 = Wrap(ix, period);
            const int y0 = Wrap(iy, period);
            const int z0 = Wrap(iz, period);
            int x1 = x0 + 1;
            int y1 = y0 + 1;
            int z1 = z0 + 1;
            if (period > 0)
            {
                if (x1 >= period)
                {
                    x1 = 0;
                }
                if (y1 >= period)
                {
                    y1 = 0;
                }
                if (z1 >= period)
                {
                    z1 = 0;
                }
            }
            const uint32_t mx[2] = {
                static_cast<uint32_t>(x0) * 0x8da6b343u,
                static_cast<uint32_t>(x1) * 0x8da6b343u,
            };
            const uint32_t my[2] = {
                static_cast<uint32_t>(y0) * 0xd8163841u,
                static_cast<uint32_t>(y1) * 0xd8163841u,
            };
            const uint32_t mz[2] = {
                static_cast<uint32_t>(z0) * 0xcb1ab31fu,
                static_cast<uint32_t>(z1) * 0xcb1ab31fu,
            };

            float value = 0.0f;
            std::array<float, 3> derivative{};
            int zSliceCount = 2;
            if (fadeZ == 0.0f && slopeZ == 0.0f)
            {
                zSliceCount = 1;
            }
            for (int dz = 0; dz < zSliceCount; ++dz)
            {
                const uint32_t hz = Hash(mz[dz] ^ seed);
                float wz = 1.0f - fadeZ;
                float sz = -slopeZ;
                if (dz != 0)
                {
                    wz = fadeZ;
                    sz = slopeZ;
                }
                const float oz = localZ - dz;
                for (int dy = 0; dy < 2; ++dy)
                {
                    const uint32_t hyz = Hash(my[dy] ^ hz);
                    float wy = 1.0f - fadeY;
                    float sy = -slopeY;
                    if (dy != 0)
                    {
                        wy = fadeY;
                        sy = slopeY;
                    }
                    const float oy = localY - dy;
                    for (int dx = 0; dx < 2; ++dx)
                    {
                        const uint32_t h = Hash(mx[dx] ^ hyz);
                        const auto gradient = GradientVector(h);
                        const float ox = localX - dx;
                        const float g = gradient[0] * ox + gradient[1] * oy + gradient[2] * oz;
                        float wx = 1.0f - fadeX;
                        float sx = -slopeX;
                        if (dx != 0)
                        {
                            wx = fadeX;
                            sx = slopeX;
                        }
                        const float weight = wx * wy * wz;
                        value += g * weight;
                        derivative[0] += gradient[0] * weight + g * sx * wy * wz;
                        derivative[1] += gradient[1] * weight + g * sy * wx * wz;
                        derivative[2] += gradient[2] * weight + g * sz * wx * wy;
                    }
                }
            }

            if (std::abs(value * 0.95f) >= 1.0f)
            {
                return {};
            }
            return {derivative[0] * 0.95f, derivative[1] * 0.95f, derivative[2] * 0.95f};
        }

        inline std::array<float, 3> CurlVector(float x, float y, float z, uint32_t seed, int period)
        {
            // Curl of three independent scalar potentials.
            const uint32_t sy = seed ^ 0x68bc21ebu;
            const uint32_t sz = seed ^ 0x02e5be93u;
            const auto gradientX = PerlinDerivative(x, y, z, seed, period);
            const auto gradientY = PerlinDerivative(x, y, z, sy, period);
            const auto gradientZ = PerlinDerivative(x, y, z, sz, period);
            return {gradientZ[1] - gradientY[2], gradientX[2] - gradientZ[0], gradientY[0] - gradientX[1]};
        }

        inline float Spectral(float x, float y, float z, uint32_t seed, int period, bool harmonic)
        {
            const float tau = 6.28318530718f;
            float sum = 0.0f;
            float norm = 0.0f;
            // No spatial lattice. Integer wavevectors for periodic synthesis, random
            // continuous wavevectors otherwise. Harmonic uses one fundamental + overtones.
            if (harmonic)
            {
                const uint32_t fundamental = Hash(seed);
                float a = Unit(fundamental) * 2.0f - 1.0f;
                float b = Unit(Hash(fundamental ^ 0x68bc21ebu)) * 2.0f - 1.0f;
                float c = Unit(Hash(fundamental ^ 0x02e5be93u)) * 2.0f - 1.0f;
                if (period > 0)
                {
                    const float invPeriod = 1.0f / static_cast<float>(period);
                    a = std::floor(a * period + 0.5f) * invPeriod;
                    b = std::floor(b * period + 0.5f) * invPeriod;
                    c = std::floor(c * period + 0.5f) * invPeriod;
                    if (a == 0.0f && b == 0.0f && c == 0.0f)
                    {
                        a = invPeriod;
                    }
                }
                const float basePhase = tau * (a * x + b * y + c * z);
                for (int wave = 0; wave < 16; ++wave)
                {
                    const float multiple = static_cast<float>(wave + 1);
                    const float amplitude = 1.0f / (multiple * multiple);
                    const float phase = tau * Unit(Hash(seed + static_cast<uint32_t>(wave) * 7919u));
                    sum += std::sin(multiple * basePhase + phase) * amplitude;
                    norm += amplitude;
                }
                return sum / norm;
            }
            float invPeriod = 0.0f;
            if (period > 0)
            {
                invPeriod = 1.0f / static_cast<float>(period);
            }
            for (int wave = 0; wave < 16; ++wave)
            {
                const uint32_t h = Hash(seed + static_cast<uint32_t>(wave) * 1013u);
                float a = Unit(h) * 2.0f - 1.0f;
                float b = Unit(Hash(h ^ 0x68bc21ebu)) * 2.0f - 1.0f;
                float c = Unit(Hash(h ^ 0x02e5be93u)) * 2.0f - 1.0f;
                if (period > 0)
                {
                    a = std::floor(a * period + 0.5f) * invPeriod;
                    b = std::floor(b * period + 0.5f) * invPeriod;
                    c = std::floor(c * period + 0.5f) * invPeriod;
                    if (a == 0.0f && b == 0.0f && c == 0.0f)
                    {
                        a = invPeriod;
                    }
                }
                const float phase = tau * Unit(Hash(seed + static_cast<uint32_t>(wave) * 7919u));
                sum += std::sin(tau * (a * x + b * y + c * z) + phase);
                norm += 1.0f;
            }
            return sum / norm;
        }

        inline float CompactWavelet(float r2)
        {
            // Laplacian of the compact radial bump (1-r^2)^5 in 3D, rescaled.
            // Its integral is zero; both value and slope vanish at the support boundary.
            const float t = (std::max)(0.0f, 1.0f - r2);
            return t * t * t * (1.0f - (11.0f / 3.0f) * r2);
        }

        inline float KernelNoise(Basis basis, float x, float y, float z, uint32_t seed, int period, float direction,
                                 float anisotropy, float kernelFrequency, float phase)
        {
            const float tau = 6.28318530718f;
            const int ix = static_cast<int>(std::floor(x));
            const int iy = static_cast<int>(std::floor(y));
            const int iz = static_cast<int>(std::floor(z));
            const float localX = x - ix;
            const float localY = y - iy;
            const float localZ = z - iz;
            float real = 0.0f;
            float imaginary = 0.0f;
            float spots = 0.0f;
            const float stretch = std::clamp(anisotropy, 1.0f, 8.0f);
            const float frequency = std::clamp(kernelFrequency, 0.25f, 8.0f);
            const bool directed = basis == Basis::AnisotropicGabor || basis == Basis::Phasor;
            float transverseStretch = 1.0f;
            float dirSin = 0.0f;
            float dirCos = 1.0f;
            if (directed)
            {
                transverseStretch = stretch;
                dirSin = std::sin(direction);
                dirCos = std::cos(direction);
            }
            const uint32_t mx[3] = {
                static_cast<uint32_t>(Wrap(ix - 1, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix, period)) * 0x8da6b343u,
                static_cast<uint32_t>(Wrap(ix + 1, period)) * 0x8da6b343u,
            };
            const uint32_t my[3] = {
                static_cast<uint32_t>(Wrap(iy - 1, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy, period)) * 0xd8163841u,
                static_cast<uint32_t>(Wrap(iy + 1, period)) * 0xd8163841u,
            };
            int maxDz = 1;
            if (localZ == 0.0f)
            {
                maxDz = 0;
            }
            for (int dz = -1; dz <= maxDz; ++dz)
            {
                const uint32_t hz = Hash(static_cast<uint32_t>(Wrap(iz + dz, period)) * 0xcb1ab31fu ^ seed);
                for (int dy = -1; dy <= 1; ++dy)
                {
                    const uint32_t hyz = Hash(my[dy + 1] ^ hz);
                    for (int dx = -1; dx <= 1; ++dx)
                    {
                        const uint32_t cellHash = Hash(mx[dx + 1] ^ hyz);
                        // Two stratified random impulses per cell: bounded work and no empty support holes.
                        for (int impulse = 0; impulse < 2; ++impulse)
                        {
                            const uint32_t h = Hash(cellHash + static_cast<uint32_t>(impulse) * 0x9e3779b9u);
                            const float a = (localX - dx) - Unit(h);
                            const float b = (localY - dy) - Unit(Hash(h ^ 0x68bc21ebu));
                            const float c = (localZ - dz) - Unit(Hash(h ^ 0x02e5be93u));
                            const float r2 = a * a + b * b + c * c;
                            if (r2 >= 1.0f)
                            {
                                continue;
                            }
                            const float t = 1.0f - r2;
                            const float weight = Unit(Hash(h ^ 0xb5297a4du)) * 2.0f - 1.0f;
                            if (basis == Basis::Wavelet)
                            {
                                real += weight * CompactWavelet(r2);
                                continue;
                            }
                            if (basis == Basis::SparseConvolution)
                            {
                                real += weight * t * t * t;
                                continue;
                            }
                            if (basis == Basis::Spot)
                            {
                                const float radius = 0.2f + 0.35f * Unit(Hash(h ^ 0x1b56c4e9u));
                                spots = (std::max)(spots, 1.0f - Smooth(radius * 0.6f, radius, std::sqrt(r2)));
                                continue;
                            }
                            float sinAngle = dirSin;
                            float cosAngle = dirCos;
                            if (!directed)
                            {
                                const float angle = tau * Unit(Hash(h ^ 0x1b56c4e9u));
                                sinAngle = std::sin(angle);
                                cosAngle = std::cos(angle);
                            }
                            const float along = a * cosAngle + b * sinAngle;
                            const float across = -a * sinAngle + b * cosAngle;
                            const float envelope =
                                std::exp(-4.0f * (along * along + across * across * transverseStretch + c * c)) * t * t;
                            const float theta = tau * frequency * along + phase + tau * Unit(Hash(h ^ 0x967a889bu));
                            if (basis == Basis::LocalRandom)
                            {
                                // Local random-phase synthesis with multiple independent frequencies.
                                real += envelope * (std::cos(theta) + 0.5f * std::cos(theta * 1.93f + h % 17u));
                            }
                            else if (basis == Basis::Phasor)
                            {
                                real += envelope * std::cos(theta);
                                imaginary += envelope * std::sin(theta);
                            }
                            else
                            {
                                real += envelope * std::cos(theta);
                            }
                        }
                    }
                }
            }
            if (basis == Basis::Spot)
            {
                return spots * 2.0f - 1.0f;
            }
            if (basis == Basis::Phasor)
            {
                return real / std::sqrt((std::max)(real * real + imaginary * imaginary, 1e-12f));
            }
            return real / (1.0f + std::fabs(real));
        }
    }

    inline float BasisNoiseConfigured(Basis basis, float x, float y, float z, uint32_t seed, int period,
                                      float direction, float anisotropy, float kernelFrequency, float phase)
    {
        switch (basis)
        {
            case Basis::Value:
                return NoiseDetail::ValueNoise(x, y, z, seed, period);
            case Basis::Worley: {
                const float f1 = NoiseDetail::WorleyDistances<false>(x, y, z, seed, period)[0];
                return NoiseDetail::Saturate(f1 * 1.2f) * 2 - 1;
            }
            case Basis::CellEdge: {
                float f1;
                float f2;
                NoiseDetail::Worley(x, y, z, seed, period, f1, f2);
                // 各ノイズ基底をフラクタル合成で同じように扱えるよう、[-1, 1] に変換する。
                return NoiseDetail::Saturate((f2 - f1) * 2.0f) * 2 - 1;
            }
            case Basis::White: {
                const int ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
                const int iz = static_cast<int>(std::floor(z));
                const uint32_t cell = NoiseDetail::Hash3(NoiseDetail::Wrap(ix, period), NoiseDetail::Wrap(iy, period),
                                                         NoiseDetail::Wrap(iz, period), seed);
                return NoiseDetail::Unit(NoiseDetail::Hash3(static_cast<int>((x - ix) * 256),
                                                            static_cast<int>((y - iy) * 256),
                                                            static_cast<int>((z - iz) * 256), cell)) *
                           2 -
                       1;
            }
            case Basis::Simplex:
                return NoiseDetail::Simplex(x, y, z, seed, period);
            case Basis::Voronoi:
                return NoiseDetail::VoronoiCell(x, y, z, seed, period);
            case Basis::Cell:
                return NoiseDetail::Unit(NoiseDetail::Hash3(NoiseDetail::Wrap(static_cast<int>(std::floor(x)), period),
                                                            NoiseDetail::Wrap(static_cast<int>(std::floor(y)), period),
                                                            NoiseDetail::Wrap(static_cast<int>(std::floor(z)), period),
                                                            seed)) *
                           2 -
                       1;
            case Basis::Gabor:
            case Basis::AnisotropicGabor:
            case Basis::Wavelet:
            case Basis::SparseConvolution:
            case Basis::Spot:
            case Basis::LocalRandom:
            case Basis::Phasor:
                return NoiseDetail::KernelNoise(basis, x, y, z, seed, period, direction, anisotropy, kernelFrequency,
                                                phase);
            case Basis::Curl: {
                const auto curl = NoiseDetail::CurlVector(x, y, z, seed, period);
                return curl[2] / (1.0f + std::fabs(curl[2]));
            }
            case Basis::ValueGradient:
                return 0.5f *
                       (NoiseDetail::ValueNoise(x, y, z, seed, period) + NoiseDetail::Perlin(x, y, z, seed, period));
            case Basis::Chevron: {
                const float tau = 6.28318530718f;
                const float offset = NoiseDetail::Unit(NoiseDetail::Hash(seed));
                const float v = y + offset;
                const float triangle = std::fabs((v - std::floor(v)) * 2 - 1);
                return std::sin(tau * (x + triangle + offset + phase / tau));
            }
            case Basis::LatticeFree:
            case Basis::Harmonic:
                return NoiseDetail::Spectral(x, y, z, seed, period, basis == Basis::Harmonic);
            case Basis::Flow:
                return NoiseDetail::Flow(x, y, z, seed, period, phase);
            case Basis::Ridged:
                return 1.0f - 2.0f * std::fabs(NoiseDetail::Perlin(x, y, z, seed, period));
            default:
                return NoiseDetail::Perlin(x, y, z, seed, period);
        }
    }

    inline float BasisNoise(Basis basis, float x, float y, float z, uint32_t seed, int period)
    {
        return BasisNoiseConfigured(basis, x, y, z, seed, period, 0.0f, 4.0f, 2.0f, 0.0f);
    }

    inline float FractalNoise(const NoiseParams& params, float x, float y, float z, bool tileable);

    // FractalNoise の [0, 1] へのクランプ前の値。0.5 付近が中心で、範囲外の値も返す。
    // 地形の高さに使うと、クランプで山頂が水平に切り取られるのを防げる。
    inline float FractalNoiseUnclamped(const NoiseParams& params, float x, float y, float z, bool tileable)
    {
        const int octaves = std::clamp(params.Octaves, 1, 12);
        float frequency = (std::max)(params.Frequency, 0.001f);
        if (params.Fractal == FractalType::None)
        {
            const int period = tileable ? (std::max)(1, static_cast<int>(std::round(frequency))) : 0;
            const float scale = tileable ? static_cast<float>(period) : frequency;
            const float value =
                BasisNoiseConfigured(params.BasisType, x * scale, y * scale, z * scale, NoiseDetail::Hash(params.Seed),
                                     period, params.Direction, params.Anisotropy, params.KernelFrequency, params.Phase);
            return value * 0.5f + 0.5f;
        }
        const float lacunarity = tileable ? (std::max)(1.0f, std::round(params.Lacunarity)) : params.Lacunarity;
        if (params.Fractal == FractalType::DomainWarp)
        {
            NoiseParams inner = params;
            inner.Fractal = FractalType::FBm;
            // 相関を抑えた 2 つの fBm 場で変形する。オフセットを周期の整数倍にしてタイル性を保つ。
            const float wx = FractalNoise(inner, x + 5.2f, y + 1.3f, z + 2.7f, tileable) * 2 - 1;
            NoiseParams second = inner;
            second.Seed = params.Seed ^ 0x9e3779b9u;
            const float wy = FractalNoise(second, x + 1.7f, y + 9.2f, z + 4.1f, tileable) * 2 - 1;
            const float s = params.WarpStrength / (std::max)(params.Frequency, 0.001f);
            return FractalNoiseUnclamped(inner, x + wx * s, y + wy * s, z + (wx - wy) * s * 0.5f, tileable);
        }
        float amplitude = 1;
        float sum = 0;
        float norm = 0;
        float weight = 1;
        for (int o = 0; o < octaves; ++o)
        {
            const int period = tileable ? (std::max)(1, static_cast<int>(std::round(frequency))) : 0;
            const float f = tileable ? static_cast<float>(period) : frequency;
            const uint32_t seed = NoiseDetail::Hash(params.Seed + static_cast<uint32_t>(o) * 1013u);
            float n = BasisNoiseConfigured(params.BasisType, x * f, y * f, z * f, seed, period, params.Direction,
                                           params.Anisotropy, params.KernelFrequency, params.Phase);
            switch (params.Fractal)
            {
                case FractalType::Ridged: {
                    n = params.RidgeOffset - std::fabs(n);
                    n *= n * weight;
                    weight = NoiseDetail::Saturate(n * 2);
                    sum += n * amplitude;
                    break;
                }
                case FractalType::Multifractal: {
                    // Product of offset signals; subtract the unit DC term after normalization.
                    weight *= 1.0f + n * amplitude;
                    sum = weight - 1.0f;
                    break;
                }
                case FractalType::HeterogeneousMultifractal: {
                    // Higher elevations receive more detail; valleys remain smooth.
                    const float signal = (n + params.RidgeOffset) * amplitude;
                    sum += o == 0 ? signal : signal * sum;
                    break;
                }
                case FractalType::Billow:
                    sum += (std::fabs(n) * 2 - 1) * amplitude;
                    break;
                case FractalType::Turbulence:
                    sum += std::fabs(n) * amplitude;
                    break;
                case FractalType::HybridMultifractal: {
                    const float signal = (n + params.RidgeOffset * 0.7f) * amplitude;
                    sum += o == 0 ? signal : signal * (std::min)(weight, 1.0f);
                    weight = (std::min)(weight * signal * 2, 1.0f);
                    break;
                }
                default:
                    sum += n * amplitude;
                    break;
            }
            norm += amplitude;
            amplitude *= params.Gain;
            frequency *= lacunarity;
        }
        float value = sum / (std::max)(norm, 1e-5f);
        switch (params.Fractal)
        {
            case FractalType::Ridged:
                return value / (std::max)(params.RidgeOffset * params.RidgeOffset, 0.25f);
            case FractalType::Turbulence:
                return value * 1.6f;
            case FractalType::HybridMultifractal:
                return value * 0.8f;
            case FractalType::Multifractal:
                return 0.5f + 0.5f * sum / (1.0f + std::fabs(sum));
            case FractalType::HeterogeneousMultifractal:
                return sum / (1.0f + std::fabs(sum));
            default:
                return value * 0.8f + 0.5f;
        }
    }

    // [0, 1] にクランプした値。テクスチャ等の既存の結果は従来と同一。
    inline float FractalNoise(const NoiseParams& params, float x, float y, float z, bool tileable)
    {
        return NoiseDetail::Saturate(FractalNoiseUnclamped(params, x, y, z, tileable));
    }

}

