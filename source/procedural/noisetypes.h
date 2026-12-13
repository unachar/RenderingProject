#pragma once

// Shared settings only. Keep sampling code out of the ECS and renderer precompiled header.
#include <array>
#include <cstdint>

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
}
