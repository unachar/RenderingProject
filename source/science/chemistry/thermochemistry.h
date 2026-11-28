#pragma once

#include <array>
#include <string_view>

namespace Science
{
    enum class GasSpecies
    {
        Methane,
        Oxygen,
        Nitrogen,
        CarbonDioxide,
        Water, // 気体
        Count
    };

    constexpr size_t GasSpeciesCount = static_cast<size_t>(GasSpecies::Count);

    // 気体の熱化学データ。NIST Chemistry WebBook の Shomate 式（Chase 1998, NIST-JANAF）。
    // c_p = A + B t + C t² + D t³ + E / t²（t = T / 1000 K）、H − H°298 = A t + B t²/2 + C t³/3 + D t⁴/4 − E/t + F − H。
    class Thermochemistry
    {
    public:
        static std::string_view Name(GasSpecies species);
        static double MolarMass(GasSpecies species); // kg/mol
        // 定圧モル比熱 [J/(mol·K)]
        static double MolarHeatCapacity(GasSpecies species, double temperatureKelvin);
        // 生成エンタルピーを含む絶対モルエンタルピー [J/mol]（基準は 298.15 K の単体）
        static double MolarEnthalpy(GasSpecies species, double temperatureKelvin);
    };

    using SpeciesAmounts = std::array<double, GasSpeciesCount>;

    // 混合気の全エンタルピー [J]（amounts は mol）
    double MixtureEnthalpy(const SpeciesAmounts& amounts, double temperatureKelvin);
    // 全エンタルピーが enthalpy になる温度を Newton 法で求める。
    double TemperatureFromEnthalpy(const SpeciesAmounts& amounts, double enthalpy, double guessKelvin);
}
