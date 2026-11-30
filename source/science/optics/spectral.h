#pragma once

#include "science/core/validationreport.h"

#include <array>
#include <complex>
#include <functional>

namespace Science
{
    using Rgb = std::array<double, 3>; // 線形 sRGB

    struct PolarizedReflectance
    {
        double S;
        double P;
    };

    // 分光の計算。波長はすべて nm。
    class Spectral
    {
    public:
        static constexpr double MinimumWavelength = 380.0;
        static constexpr double MaximumWavelength = 780.0;

        // CIE 1931 2° 等色関数の多峰ガウス近似（Wyman, Sloan & Shirley 2013, JCGT 2(2)）
        static std::array<double, 3> ColorMatching(double wavelength);
        // Planck の分光放射輝度 [W/(m²·sr·m)]
        static double PlanckRadiance(double wavelength, double temperatureKelvin);
        // 黒体の色度 (x, y)
        static std::array<double, 2> BlackbodyChromaticity(double temperatureKelvin);
        // 黒体の色（線形 sRGB、輝度 Y = 1 に正規化）
        static Rgb BlackbodyColor(double temperatureKelvin);
        // 分光反射率を、色温度 6504 K の黒体（D65 の近似）で照らしたときの色（完全白色 = Y 1）
        static Rgb ReflectanceColor(const std::function<double(double)>& reflectance);
        static Rgb XyzToLinearSrgb(const std::array<double, 3>& xyz);

        // 薄膜干渉：屈折率 n₀ の媒質から、厚さ d [nm]・屈折率 n₁ の膜を通して基板 n₂（複素）へ垂直入射したときの反射率。
        // Airy の式（多重反射の和）。
        static double ThinFilmReflectance(double wavelength, double ambientIndex, double filmIndex, double thicknessNanometers,
                                          std::complex<double> substrateIndex);
        // 平坦な単層膜。波長・膜厚は nm、入射角は法線から [0, π/2) rad。
        // 周囲と膜は透明で屈折率は正。基板は実部が正、虚部が非負の受動媒質。
        static PolarizedReflectance ThinFilmReflectanceAtAngle(double wavelength, double ambientIndex, double filmIndex,
                                                              double thicknessNanometers, std::complex<double> substrateIndex,
                                                              double incidenceRadians);
        // BK7 の Sellmeier 式（SCHOTT のデータシート）
        static double Bk7RefractiveIndex(double wavelength);
        // 乾燥空気の屈折率（可視域、Smith & Weintraub の近似 (n−1)×10⁶ = 77.6 p/T、p は hPa）
        static double AirRefractiveIndex(double pressurePascals, double temperatureKelvin);
    };

    // 1. 黒体 6500 K の色度、2. Wien の変位則、3. 4 分の 1 波長反射防止膜の最小反射率、4. BK7 の n_d
    ValidationReport RunSpectralValidation();
}
