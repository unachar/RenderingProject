#include "substancedatabase.h"

#include <algorithm>
#include <array>

namespace Science
{
    namespace
    {
        constexpr std::string_view RompsSource = "Romps (2017) J. Atmos. Sci. 74, 3891, doi:10.1175/JAS-D-17-0102.1";

        constexpr std::array<Substance, static_cast<size_t>(SubstanceId::Count)> Substances{{
            {SubstanceId::DryAir, "乾燥空気", MaterialPhase::Gas, 0.0289647, 287.04, 719.0, 0.0, RompsSource},
            {SubstanceId::WaterVapor, "水蒸気", MaterialPhase::Gas, 0.01801528, 461.0, 1418.0, 0.0, RompsSource},
            // 密度は 0–30 °C で 0.4 % 以内（Kell 1975）。雲粒の光学計算に使う。
            {SubstanceId::LiquidWater, "液体の水", MaterialPhase::Liquid, 0.01801528, 0.0, 4119.0, 1000.0,
             "比熱: Romps (2017) / 密度: Kell (1975) J. Chem. Eng. Data 20, 97"},
        }};
    }

    const Substance& SubstanceDatabase::Get(SubstanceId id)
    {
        return Substances[std::clamp(static_cast<size_t>(id), size_t{0}, Substances.size() - 1)];
    }

    double SubstanceDatabase::SaturationVaporPressureOverLiquid(double temperatureKelvin)
    {
        const Substance& vapor = Get(SubstanceId::WaterVapor);
        const Substance& liquid = Get(SubstanceId::LiquidWater);
        const double vaporIsobaric = vapor.IsochoricHeatCapacity + vapor.SpecificGasConstant;
        const double power = (vaporIsobaric - liquid.IsochoricHeatCapacity) / vapor.SpecificGasConstant;
        const double exponent = (WaterPhaseConstants::VaporizationEnergyAtTriple -
                                 (vapor.IsochoricHeatCapacity - liquid.IsochoricHeatCapacity) *
                                     WaterPhaseConstants::TriplePointTemperature) /
                                vapor.SpecificGasConstant;
        const double ratio = temperatureKelvin / WaterPhaseConstants::TriplePointTemperature;
        return WaterPhaseConstants::TriplePointPressure *
               std::exp(power * std::log(ratio) +
                        exponent * (1.0 / WaterPhaseConstants::TriplePointTemperature - 1.0 / temperatureKelvin));
    }

    double SubstanceDatabase::LatentHeatOfVaporization(double temperatureKelvin)
    {
        const Substance& vapor = Get(SubstanceId::WaterVapor);
        const Substance& liquid = Get(SubstanceId::LiquidWater);
        return WaterPhaseConstants::VaporizationEnergyAtTriple + vapor.SpecificGasConstant * temperatureKelvin +
               (vapor.IsochoricHeatCapacity - liquid.IsochoricHeatCapacity) *
                   (temperatureKelvin - WaterPhaseConstants::TriplePointTemperature);
    }

    double SubstanceDatabase::SaturationSpecificHumidity(double temperatureKelvin, double pressurePascals)
    {
        const double saturation = SaturationVaporPressureOverLiquid(temperatureKelvin);
        const double epsilon = MolecularWeightRatio();
        // 気圧が飽和水蒸気圧を下回る（沸騰）領域では比湿 1 を上限とする。
        const double denominator = std::max(pressurePascals - (1.0 - epsilon) * saturation, epsilon * saturation);
        return std::min(epsilon * saturation / denominator, 1.0);
    }

    double SubstanceDatabase::DryAirIsobaricHeatCapacity()
    {
        const Substance& air = Get(SubstanceId::DryAir);
        return air.IsochoricHeatCapacity + air.SpecificGasConstant;
    }

    double SubstanceDatabase::MolecularWeightRatio()
    {
        return Get(SubstanceId::DryAir).SpecificGasConstant / Get(SubstanceId::WaterVapor).SpecificGasConstant;
    }
}
