#pragma once

#include <cmath>
#include <optional>

namespace Science
{
    struct CloudParcel
    {
        double TemperatureCelsius = 20.0;
        double RelativeHumidityPercent = 85.0; // With respect to liquid water.
        double PressureHectopascals = 1013.25;
    };

    struct LiftingCondensationLevel
    {
        double RiseMeters;
        double TemperatureCelsius;
    };

    // Romps (2017), https://doi.org/10.1175/JAS-D-17-0102.1
    // Solve the liquid-water saturation condition of Eq. (18) numerically.
    inline std::optional<LiftingCondensationLevel> FindLiftingCondensationLevel(const CloudParcel& parcel)
    {
        constexpr double KelvinOffset = 273.15;
        constexpr double TriplePointKelvin = 273.16;
        constexpr double TriplePointPressurePa = 611.65;
        constexpr double LowestLiquidTemperatureKelvin = 235.0; // Near homogeneous freezing.
        constexpr double DryAirGasConstant = 287.04;
        constexpr double VaporGasConstant = 461.0;
        constexpr double DryAirHeatCapacity = 719.0 + DryAirGasConstant;
        constexpr double VaporHeatCapacity = 1418.0 + VaporGasConstant;
        constexpr double LiquidHeatCapacity = 4119.0;
        constexpr double Gravity = 9.81;
        constexpr double SaturationPower = (VaporHeatCapacity - LiquidHeatCapacity) / VaporGasConstant;
        constexpr double SaturationExponentKelvin =
            (2.3740e6 - (1418.0 - LiquidHeatCapacity) * TriplePointKelvin) / VaporGasConstant;

        const double temperature = parcel.TemperatureCelsius + KelvinOffset;
        const double relativeHumidity = parcel.RelativeHumidityPercent / 100.0;
        const double pressurePa = parcel.PressureHectopascals * 100.0;
        if (!std::isfinite(temperature) || temperature < LowestLiquidTemperatureKelvin || temperature > 330.0 ||
            !(relativeHumidity > 0.0 && relativeHumidity <= 1.0) || !std::isfinite(pressurePa) || pressurePa <= 0.0)
        {
            return std::nullopt;
        }

        const double saturationPressure =
            TriplePointPressurePa * std::exp(SaturationPower * std::log(temperature / TriplePointKelvin) +
                                             SaturationExponentKelvin * (1.0 / TriplePointKelvin - 1.0 / temperature));
        const double vaporPressure = relativeHumidity * saturationPressure;
        if (vaporPressure >= pressurePa)
        {
            return std::nullopt;
        }
        if (relativeHumidity == 1.0)
        {
            return LiftingCondensationLevel{0.0, parcel.TemperatureCelsius};
        }

        const double vaporMassFraction = DryAirGasConstant * vaporPressure /
            (VaporGasConstant * (pressurePa - vaporPressure) + DryAirGasConstant * vaporPressure);
        const double gasConstant = DryAirGasConstant + vaporMassFraction * (VaporGasConstant - DryAirGasConstant);
        const double heatCapacity = DryAirHeatCapacity + vaporMassFraction * (VaporHeatCapacity - DryAirHeatCapacity);
        const double logInitialHumidity = std::log(relativeHumidity);
        const double logTemperatureRatioFactor = heatCapacity / gasConstant - SaturationPower;
        // Before saturation, vapor pressure follows the parcel's dry adiabat.
        const auto logSaturationRatio = [&](double liftedTemperature) {
            return logInitialHumidity + logTemperatureRatioFactor * std::log(liftedTemperature / temperature) +
                   SaturationExponentKelvin * (1.0 / liftedTemperature - 1.0 / temperature);
        };

        double cold = LowestLiquidTemperatureKelvin;
        double warm = temperature;
        if (logSaturationRatio(cold) < 0.0)
        {
            return std::nullopt;
        }
        for (int iteration = 0; iteration < 24; ++iteration)
        {
            const double middle = (cold + warm) * 0.5;
            if (logSaturationRatio(middle) >= 0.0)
            {
                cold = middle;
            }
            else
            {
                warm = middle;
            }
        }
        const double condensationTemperature = (cold + warm) * 0.5;
        return LiftingCondensationLevel{
            heatCapacity * (temperature - condensationTemperature) / Gravity, condensationTemperature - KelvinOffset};
    }
}
