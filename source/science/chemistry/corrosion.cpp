#include "corrosion.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double BoltzmannElectronVolts = 8.617333262e-5; // eV/K（CODATA 2018）

        // ISO 9223 の炭素鋼の温度項
        double SteelTemperatureTerm(double temperatureCelsius)
        {
            return temperatureCelsius <= 10.0 ? 0.150 * (temperatureCelsius - 10.0) : -0.054 * (temperatureCelsius - 10.0);
        }
    }

    double AtmosphericCorrosion::FirstYearRateMicrometers(const CorrosionEnvironment& e)
    {
        const double sulfur = std::max(e.SulfurDioxideDeposition, 0.0);
        const double chloride = std::max(e.ChlorideDeposition, 0.0);
        const double humidity = std::clamp(e.RelativeHumidityPercent, 0.0, 100.0);
        return 1.77 * std::pow(sulfur, 0.52) * std::exp(0.020 * humidity + SteelTemperatureTerm(e.TemperatureCelsius)) +
               0.102 * std::pow(chloride, 0.62) * std::exp(0.033 * humidity + 0.040 * e.TemperatureCelsius);
    }

    double AtmosphericCorrosion::DepthMicrometers(const CorrosionEnvironment& environment, double years)
    {
        return FirstYearRateMicrometers(environment) * std::pow(std::max(years, 0.0), SteelTimeExponent);
    }

    double AtmosphericCorrosion::AdvanceDepth(double depthMicrometers, const CorrosionEnvironment& environment, double years)
    {
        const double rate = FirstYearRateMicrometers(environment);
        if (rate <= 0.0 || years <= 0.0)
        {
            return depthMicrometers;
        }
        const double equivalentYears = std::pow(std::max(depthMicrometers, 0.0) / rate, 1.0 / SteelTimeExponent);
        return rate * std::pow(equivalentYears + years, SteelTimeExponent);
    }

    ThermalOxidation::Coefficients ThermalOxidation::DryOxygen(double temperatureKelvin)
    {
        const double kt = BoltzmannElectronVolts * temperatureKelvin;
        return {7.72e2 * std::exp(-1.23 / kt), 6.23e6 * std::exp(-2.0 / kt)};
    }

    double ThermalOxidation::Thickness(double initialMicrometers, double temperatureKelvin, double hours)
    {
        const Coefficients c = DryOxygen(temperatureKelvin);
        const double a = c.A();
        // τ は初期厚さ x0 から決まる：x0² + A x0 = B τ
        const double tau = (initialMicrometers * initialMicrometers + a * initialMicrometers) / c.Parabolic;
        const double t = std::max(hours, 0.0) + tau;
        return 0.5 * a * (std::sqrt(1.0 + 4.0 * c.Parabolic * t / (a * a)) - 1.0);
    }

    ValidationReport RunCorrosionValidation()
    {
        ValidationReport report;
        CorrosionEnvironment below;
        below.TemperatureCelsius = 10.0 - 1.0e-9;
        CorrosionEnvironment above = below;
        above.TemperatureCelsius = 10.0 + 1.0e-9;
        report.push_back({"ISO 9223 の温度項の 10 °C での連続性", AtmosphericCorrosion::FirstYearRateMicrometers(above),
                          AtmosphericCorrosion::FirstYearRateMicrometers(below), 1.0e-6, "µm/年", "ISO 9223:2012"});

        const CorrosionEnvironment urban; // 既定値：15 °C、70 %、P_d 5、S_d 3
        const double rate = AtmosphericCorrosion::FirstYearRateMicrometers(urban);
        report.push_back({"ISO 9224 の 1 年後の深さ", AtmosphericCorrosion::DepthMicrometers(urban, 1.0), rate, 1.0e-12,
                          "µm", "D = r t^b"});

        double depth = 0.0;
        const int steps = 3650;
        for (int step = 0; step < steps; ++step)
        {
            depth = AtmosphericCorrosion::AdvanceDepth(depth, urban, 10.0 / steps);
        }
        report.push_back({"日ごとに進めた 10 年後の深さ", depth, AtmosphericCorrosion::DepthMicrometers(urban, 10.0), 1.0e-9,
                          "µm", "等価時間による継続"});

        // Deal & Grove 1965 Table I（乾燥 O₂、1000 °C）：A = 0.165 µm、B = 0.0117 µm²/h。
        // Arrhenius の当てはめ式からの値は表の値と 15 % ほどずれる（論文の当てはめ誤差）。
        const auto at1000 = ThermalOxidation::DryOxygen(1273.15);
        report.push_back({"Deal–Grove 1000 °C 乾燥の B", at1000.Parabolic, 0.0117, 0.0117 * 0.15, "µm²/h",
                          "Deal & Grove 1965 Table I"});
        report.push_back({"Deal–Grove 1000 °C 乾燥の A", at1000.A(), 0.165, 0.165 * 0.20, "µm", "Deal & Grove 1965 Table I"});

        // 刻み積分 dx/dt = B / (2x + A) と閉形式
        double x = 0.025;
        const double hours = 2.0;
        const int oxideSteps = 20000;
        for (int step = 0; step < oxideSteps; ++step)
        {
            const double dt = hours / oxideSteps;
            const double half = x + 0.5 * dt * at1000.Parabolic / (2.0 * x + at1000.A());
            x += dt * at1000.Parabolic / (2.0 * half + at1000.A());
        }
        report.push_back({"酸化膜の刻み積分と閉形式（1000 °C、2 時間）", x, ThermalOxidation::Thickness(0.025, 1273.15, hours),
                          1.0e-7, "µm", "x² + A x = B (t + τ)"});
        return report;
    }
}
