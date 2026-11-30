#pragma once

#include <cmath>
#include <string>
#include <string_view>
#include <vector>

namespace Science
{
    struct SubstanceDefinition;
    enum class SubstanceId
    {
        DryAir,
        WaterVapor,
        LiquidWater,
        Count
    };

    enum class MaterialPhase
    {
        Gas,
        Liquid,
        Solid
    };

    // 物性値は出典の値をそのまま保持する。表示上の倍率や調整値はここに入れない。
    struct Substance
    {
        SubstanceId Id;
        std::string_view Name;
        MaterialPhase Phase;
        double MolarMassKilogramsPerMole;
        double SpecificGasConstant;            // J/(kg·K)。気体以外は 0
        double IsochoricHeatCapacity;           // J/(kg·K)。液体では比熱（c_v ≈ c_p）
        double DensityKilogramsPerCubicMeter;  // 凝縮相のみ。気体は状態方程式から求める
        std::string_view Source;
    };

    // 水の相変化に使う定数。Romps (2017) の Eq. (1)–(3) と同じ組で、
    // 既存の持ち上げ凝結高度（cloudthermodynamics.h）とも一致させる。
    struct WaterPhaseConstants
    {
        static constexpr double TriplePointTemperature = 273.16;   // K
        static constexpr double TriplePointPressure = 611.65;      // Pa
        static constexpr double VaporizationEnergyAtTriple = 2.3740e6; // E₀ᵥ, J/kg
    };

    class SubstanceDatabase
    {
    public:
        static const Substance& Get(SubstanceId id);
        static const std::vector<SubstanceDefinition>& MatterPresets();
        static const SubstanceDefinition* FindMatterPreset(const std::string& id);

        // 液体の水に対する飽和水蒸気圧 [Pa]。Romps (2017) Eq. (4)。
        static double SaturationVaporPressureOverLiquid(double temperatureKelvin);
        // 蒸発潜熱 L(T) [J/kg]。Romps (2017) Eq. (5) の温度依存形（Kirchhoff の式）。
        static double LatentHeatOfVaporization(double temperatureKelvin);
        // 気圧 p [Pa] の湿潤空気における飽和比湿 [kg/kg]
        static double SaturationSpecificHumidity(double temperatureKelvin, double pressurePascals);
        // 乾燥空気の定圧比熱 [J/(kg·K)]
        static double DryAirIsobaricHeatCapacity();
        // R_d / R_v
        static double MolecularWeightRatio();
    };
}
