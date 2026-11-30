#include "spectral.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double PlanckConstant = 6.62607015e-34; // J·s（定義値）
        constexpr double SpeedOfLight = 299792458.0;      // m/s（定義値）
        constexpr double BoltzmannConstant = 1.380649e-23; // J/K（定義値）
        constexpr double WienConstant = 2.897771955e-3;   // m·K（CODATA 2018）
        constexpr double IntegrationStep = 1.0;           // nm
        constexpr double IlluminantTemperature = 6504.0;

        // 区分ガウス：中心より短波長側と長波長側で幅が異なる
        double PiecewiseGaussian(double wavelength, double center, double shortWidth, double longWidth)
        {
            const double t = (wavelength - center) / (wavelength < center ? shortWidth : longWidth);
            return std::exp(-0.5 * t * t);
        }

        template <class Function>
        std::array<double, 3> IntegrateXyz(Function&& spectrum)
        {
            std::array<double, 3> xyz{};
            for (double wavelength = Spectral::MinimumWavelength; wavelength <= Spectral::MaximumWavelength;
                 wavelength += IntegrationStep)
            {
                const auto cmf = Spectral::ColorMatching(wavelength);
                const double value = spectrum(wavelength);
                for (int channel = 0; channel < 3; ++channel)
                {
                    xyz[channel] += cmf[channel] * value * IntegrationStep;
                }
            }
            return xyz;
        }
    }

    std::array<double, 3> Spectral::ColorMatching(double wavelength)
    {
        const double x = 1.056 * PiecewiseGaussian(wavelength, 599.8, 37.9, 31.0) +
                         0.362 * PiecewiseGaussian(wavelength, 442.0, 16.0, 26.7) -
                         0.065 * PiecewiseGaussian(wavelength, 501.1, 20.4, 26.2);
        const double y = 0.821 * PiecewiseGaussian(wavelength, 568.8, 46.9, 40.5) +
                         0.286 * PiecewiseGaussian(wavelength, 530.9, 16.3, 31.1);
        const double z = 1.217 * PiecewiseGaussian(wavelength, 437.0, 11.8, 36.0) +
                         0.681 * PiecewiseGaussian(wavelength, 459.0, 26.0, 13.8);
        return {x, y, z};
    }

    double Spectral::PlanckRadiance(double wavelength, double temperatureKelvin)
    {
        const double lambda = wavelength * 1.0e-9;
        const double exponent = PlanckConstant * SpeedOfLight / (lambda * BoltzmannConstant * temperatureKelvin);
        return 2.0 * PlanckConstant * SpeedOfLight * SpeedOfLight / std::pow(lambda, 5.0) / std::expm1(exponent);
    }

    std::array<double, 2> Spectral::BlackbodyChromaticity(double temperatureKelvin)
    {
        const auto xyz = IntegrateXyz([&](double wavelength) { return PlanckRadiance(wavelength, temperatureKelvin); });
        const double sum = xyz[0] + xyz[1] + xyz[2];
        return {xyz[0] / sum, xyz[1] / sum};
    }

    Rgb Spectral::XyzToLinearSrgb(const std::array<double, 3>& xyz)
    {
        // IEC 61966-2-1（D65 白色点）
        return {3.2406 * xyz[0] - 1.5372 * xyz[1] - 0.4986 * xyz[2],
                -0.9689 * xyz[0] + 1.8758 * xyz[1] + 0.0415 * xyz[2],
                0.0557 * xyz[0] - 0.2040 * xyz[1] + 1.0570 * xyz[2]};
    }

    Rgb Spectral::BlackbodyColor(double temperatureKelvin)
    {
        auto xyz = IntegrateXyz([&](double wavelength) { return PlanckRadiance(wavelength, temperatureKelvin); });
        const double luminance = xyz[1];
        for (double& value : xyz)
        {
            value /= luminance;
        }
        return XyzToLinearSrgb(xyz);
    }

    Rgb Spectral::ReflectanceColor(const std::function<double(double)>& reflectance)
    {
        const auto white = IntegrateXyz([](double wavelength) { return PlanckRadiance(wavelength, IlluminantTemperature); });
        auto xyz = IntegrateXyz([&](double wavelength) {
            return PlanckRadiance(wavelength, IlluminantTemperature) * reflectance(wavelength);
        });
        for (double& value : xyz)
        {
            value /= white[1];
        }
        return XyzToLinearSrgb(xyz);
    }

    double Spectral::ThinFilmReflectance(double wavelength, double ambientIndex, double filmIndex,
                                         double thicknessNanometers, std::complex<double> substrateIndex)
    {
        using Complex = std::complex<double>;
        const Complex n0(ambientIndex, 0.0);
        const Complex n1(filmIndex, 0.0);
        const Complex r01 = (n0 - n1) / (n0 + n1);
        const Complex r12 = (n1 - substrateIndex) / (n1 + substrateIndex);
        // 膜を往復する位相差 δ = 4π n₁ d / λ
        const double delta = 4.0 * Units::Pi * filmIndex * thicknessNanometers / wavelength;
        const Complex phase = std::exp(Complex(0.0, delta));
        const Complex r = (r01 + r12 * phase) / (1.0 + r01 * r12 * phase);
        return std::norm(r);
    }

    PolarizedReflectance Spectral::ThinFilmReflectanceAtAngle(double wavelength, double ambientIndex, double filmIndex,
                                                            double thicknessNanometers, std::complex<double> substrateIndex,
                                                            double incidenceRadians)
    {
        using Complex = std::complex<double>;
        const double ambientSquared = ambientIndex * ambientIndex;
        const double filmSquared = filmIndex * filmIndex;
        const Complex substrateSquared = substrateIndex * substrateIndex;
        const double ambientNormal = ambientIndex * std::cos(incidenceRadians);
        const double tangential = ambientIndex * std::sin(incidenceRadians);
        const double tangentialSquared = tangential * tangential;
        const Complex filmNormal = std::sqrt(Complex(filmSquared - tangentialSquared, 0.0));
        const Complex substrateNormal = std::sqrt(substrateSquared - tangentialSquared);

        // Byrnes, arXiv:1603.02720, §§2–4。q = n cos θ とし、臨界角でも連続な (exp(i L q) − 1) / q を使う。
        const double roundTrip = 4.0 * Units::Pi * thicknessNanometers / wavelength;
        Complex phasePerFilmNormal(0.0, roundTrip);
        if (filmNormal.imag() > 0.0)
        {
            phasePerFilmNormal = std::expm1(-roundTrip * filmNormal.imag()) / filmNormal;
        }
        else if (filmNormal.real() > 0.0)
        {
            const double phase = roundTrip * filmNormal.real();
            const double halfPhaseSine = std::sin(0.5 * phase);
            phasePerFilmNormal = Complex(-2.0 * halfPhaseSine * halfPhaseSine, std::sin(phase)) / filmNormal.real();
        }

        const auto reflectance = [](double ambient, Complex film, Complex substrate, Complex phasePerFilm) {
            // Airy の式に Fresnel 係数を代入し、膜の法線方向波数で約分した形。
            const Complex coupling = (film - substrate) * phasePerFilm;
            const Complex numerator = 2.0 * (ambient - substrate) + (ambient + film) * coupling;
            const Complex denominator = 2.0 * (ambient + substrate) + (ambient - film) * coupling;
            return std::norm(numerator / denominator);
        };
        return {reflectance(ambientNormal, filmNormal, substrateNormal, phasePerFilmNormal),
                reflectance(ambientNormal / ambientSquared, filmNormal / filmSquared, substrateNormal / substrateSquared,
                            phasePerFilmNormal * filmSquared)};
    }

    double Spectral::Bk7RefractiveIndex(double wavelength)
    {
        const double l2 = (wavelength * 1.0e-3) * (wavelength * 1.0e-3); // µm²
        const double n2 = 1.0 + 1.03961212 * l2 / (l2 - 0.00600069867) + 0.231792344 * l2 / (l2 - 0.0200179144) +
                          1.01046945 * l2 / (l2 - 103.560653);
        return std::sqrt(n2);
    }

    double Spectral::AirRefractiveIndex(double pressurePascals, double temperatureKelvin)
    {
        return 1.0 + 77.6e-6 * (pressurePascals / 100.0) / temperatureKelvin;
    }

    ValidationReport RunSpectralValidation()
    {
        ValidationReport report;
        const auto chromaticity = Spectral::BlackbodyChromaticity(6500.0);
        // 黒体軌跡 6500 K の色度（CIE 1931）。等色関数の近似誤差を許容する。
        report.push_back({"黒体 6500 K の色度 x", chromaticity[0], 0.3135, 0.003, "", "CIE 1931 黒体軌跡"});
        report.push_back({"黒体 6500 K の色度 y", chromaticity[1], 0.3236, 0.003, "", "CIE 1931 黒体軌跡"});

        // Wien の変位則：5800 K の放射輝度が最大になる波長
        double peak = 0.0;
        double peakValue = 0.0;
        for (double wavelength = 300.0; wavelength <= 1000.0; wavelength += 0.1)
        {
            const double value = Spectral::PlanckRadiance(wavelength, 5800.0);
            if (value > peakValue)
            {
                peakValue = value;
                peak = wavelength;
            }
        }
        report.push_back({"Wien の変位則 5800 K のピーク波長", peak, WienConstant / 5800.0 * 1.0e9, 0.1, "nm", "λ_max = b / T"});

        // 4 分の 1 波長の MgF₂（n = 1.38）膜を BK7（n = 1.52）に付けたとき、設計波長での反射率
        const double design = 550.0;
        const double film = 1.38;
        const double glass = 1.52;
        const double minimum = Spectral::ThinFilmReflectance(design, 1.0, film, design / (4.0 * film), {glass, 0.0});
        const double expected = std::pow((glass - film * film) / (glass + film * film), 2.0);
        report.push_back({"4 分の 1 波長反射防止膜の反射率", minimum, expected, 1.0e-12, "", "R = ((n₀n₂ − n₁²)/(n₀n₂ + n₁²))²"});

        report.push_back({"BK7 の屈折率 n_d（587.56 nm）", Spectral::Bk7RefractiveIndex(587.56), 1.5168, 1.0e-4, "",
                          "SCHOTT データシート"});
        return report;
    }
}
