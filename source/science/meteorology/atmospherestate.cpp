#include "atmospherestate.h"

#include "science/cloudthermodynamics.h"
#include "science/core/unitsystem.h"
#include "science/matter/substancedatabase.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        float Bounded(float value, float fallback, float low, float high)
        {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        }

        double SpecificHumidityFromRelative(double relativeHumidity, double temperature, double pressure)
        {
            const double epsilon = SubstanceDatabase::MolecularWeightRatio();
            const double vaporPressure =
                std::min(relativeHumidity * SubstanceDatabase::SaturationVaporPressureOverLiquid(temperature), pressure * 0.5);
            return epsilon * vaporPressure / (pressure - (1.0 - epsilon) * vaporPressure);
        }

        double VirtualTemperature(double temperature, double specificHumidity)
        {
            const double epsilon = SubstanceDatabase::MolecularWeightRatio();
            return temperature * (1.0 + (1.0 / epsilon - 1.0) * specificHumidity);
        }

        double Kappa()
        {
            return SubstanceDatabase::Get(SubstanceId::DryAir).SpecificGasConstant /
                   SubstanceDatabase::DryAirIsobaricHeatCapacity();
        }

        double Exner(double pressure)
        {
            return std::pow(pressure / Units::StandardPressure, Kappa());
        }
    }

    void AtmosphereSettings::Validate()
    {
        MetersPerWorldUnit = Bounded(MetersPerWorldUnit, 1.0f, 0.01f, 1000.0f);
        GroundWorldHeight = Bounded(GroundWorldHeight, 0.0f, -100000.0f, 100000.0f);
        SurfaceTemperatureCelsius = Bounded(SurfaceTemperatureCelsius, 25.0f, -30.0f, 45.0f);
        SurfacePressureHectopascals = Bounded(SurfacePressureHectopascals, 1013.25f, 500.0f, 1100.0f);
        SurfaceRelativeHumidityPercent = Bounded(SurfaceRelativeHumidityPercent, 70.0f, 1.0f, 100.0f);
        BoundaryLayerDepthMeters = Bounded(BoundaryLayerDepthMeters, 1000.0f, 0.0f, 4000.0f);
        FreeLapseRateKelvinPerKilometer = Bounded(FreeLapseRateKelvinPerKilometer, 6.5f, 0.0f, 9.8f);
        FreeRelativeHumidityPercent = Bounded(FreeRelativeHumidityPercent, 75.0f, 1.0f, 100.0f);
        InversionHeightMeters = Bounded(InversionHeightMeters, 2000.0f, 0.0f, 15000.0f);
        InversionStrengthKelvin = Bounded(InversionStrengthKelvin, 4.0f, 0.0f, 20.0f);
        AboveInversionRelativeHumidityPercent = Bounded(AboveInversionRelativeHumidityPercent, 30.0f, 1.0f, 100.0f);
        AboveInversionLapseRateKelvinPerKilometer = Bounded(AboveInversionLapseRateKelvinPerKilometer, 4.0f, 0.0f, 9.8f);
        TropopauseHeightMeters = Bounded(TropopauseHeightMeters, 11000.0f, 2000.0f, 18000.0f);
        WindSpeedMetersPerSecond = Bounded(WindSpeedMetersPerSecond, 5.0f, 0.0f, 60.0f);
        WindDirectionDegrees = Bounded(WindDirectionDegrees, 0.0f, -360.0f, 360.0f);
        WindShearMetersPerSecond = Bounded(WindShearMetersPerSecond, 0.0f, 0.0f, 40.0f);
        ShearLayerTopMeters = Bounded(ShearLayerTopMeters, 10000.0f, 500.0f, 18000.0f);
        SensibleHeatFluxWattsPerSquareMeter = Bounded(SensibleHeatFluxWattsPerSquareMeter, 60.0f, -100.0f, 800.0f);
        LatentHeatFluxWattsPerSquareMeter = Bounded(LatentHeatFluxWattsPerSquareMeter, 180.0f, -100.0f, 1000.0f);
        RadiativeCoolingKelvinPerDay = Bounded(RadiativeCoolingKelvinPerDay, 2.0f, 0.0f, 20.0f);
        CloudDropletNumberPerCubicCentimeter = Bounded(CloudDropletNumberPerCubicCentimeter, 150.0f, 10.0f, 3000.0f);
    }

    AtmosphereProfile::AtmosphereProfile(const AtmosphereSettings& settings) : m_Settings(settings)
    {
        m_Settings.Validate();
        const double gravity = Units::StandardGravity;
        const double dryGasConstant = SubstanceDatabase::Get(SubstanceId::DryAir).SpecificGasConstant;
        const double surfaceTemperature = Units::CelsiusToKelvin(m_Settings.SurfaceTemperatureCelsius);
        const double surfacePressure = Units::HectopascalsToPascals(m_Settings.SurfacePressureHectopascals);
        const double surfaceHumidity = SpecificHumidityFromRelative(m_Settings.SurfaceRelativeHumidityPercent / 100.0,
                                                                    surfaceTemperature, surfacePressure);
        const double mixedPotentialTemperature = surfaceTemperature / Exner(surfacePressure);
        const double boundaryLayerTop = m_Settings.BoundaryLayerDepthMeters;
        const double lapseRate = Units::KelvinPerKilometerToKelvinPerMeter(m_Settings.FreeLapseRateKelvinPerKilometer);
        const double tropopause = std::max<double>(m_Settings.TropopauseHeightMeters, boundaryLayerTop);
        const double freeHumidity = m_Settings.FreeRelativeHumidityPercent / 100.0;
        const double inversionHeight = std::max<double>(m_Settings.InversionHeightMeters, boundaryLayerTop);
        const double inversionStrength = m_Settings.InversionStrengthKelvin;
        const double aboveInversionHumidity = m_Settings.AboveInversionRelativeHumidityPercent / 100.0;
        const double aboveInversionLapseRate =
            Units::KelvinPerKilometerToKelvinPerMeter(m_Settings.AboveInversionLapseRateKelvinPerKilometer);

        // 混合層の上端の気温は、積分の途中で混合層を抜けたときに確定する。
        double boundaryLayerTopTemperature = surfaceTemperature;
        const auto state = [&](double height, double pressure) {
            AtmosphereSample sample{};
            sample.PressurePascals = pressure;
            sample.ExnerFunction = Exner(pressure);
            if (height <= boundaryLayerTop)
            {
                sample.TemperatureKelvin = mixedPotentialTemperature * sample.ExnerFunction;
                sample.SpecificHumidity = surfaceHumidity;
            }
            else
            {
                const double capped = std::min(height, tropopause);
                const bool aboveInversion = inversionStrength > 0.0 && height > inversionHeight;
                // 逆転層の上下で気温減率を切り替える（逆転層がなければ全体を自由大気の減率にする）。
                double temperature = boundaryLayerTopTemperature;
                if (inversionStrength > 0.0)
                {
                    temperature -= lapseRate * (std::min(capped, inversionHeight) - boundaryLayerTop);
                    if (aboveInversion)
                    {
                        temperature += inversionStrength - aboveInversionLapseRate * std::max(capped - inversionHeight, 0.0);
                    }
                }
                else
                {
                    temperature -= lapseRate * (capped - boundaryLayerTop);
                }
                sample.TemperatureKelvin = std::max(temperature, 150.0);
                sample.SpecificHumidity = SpecificHumidityFromRelative(
                    aboveInversion ? aboveInversionHumidity : freeHumidity, sample.TemperatureKelvin, pressure);
            }
            sample.PotentialTemperatureKelvin = sample.TemperatureKelvin / sample.ExnerFunction;
            sample.DensityKilogramsPerCubicMeter =
                pressure / (dryGasConstant * VirtualTemperature(sample.TemperatureKelvin, sample.SpecificHumidity));
            return sample;
        };

        const int levelCount = static_cast<int>(TopMeters / LevelSpacingMeters) + 1;
        m_Levels.reserve(levelCount);
        m_Levels.push_back(state(0.0, surfacePressure));
        for (int level = 1; level < levelCount; ++level)
        {
            const double height = level * LevelSpacingMeters;
            const AtmosphereSample& below = m_Levels.back();
            if (height - LevelSpacingMeters <= boundaryLayerTop)
            {
                boundaryLayerTopTemperature = below.TemperatureKelvin;
            }
            // 静水圧平衡 dp/dz = −g p / (R_d T_v) を予測子・修正子（Heun 法）で積分する。
            const double belowVirtual = VirtualTemperature(below.TemperatureKelvin, below.SpecificHumidity);
            const double predicted =
                below.PressurePascals * std::exp(-gravity * LevelSpacingMeters / (dryGasConstant * belowVirtual));
            const AtmosphereSample guess = state(height, predicted);
            const double meanVirtual =
                0.5 * (belowVirtual + VirtualTemperature(guess.TemperatureKelvin, guess.SpecificHumidity));
            const double pressure =
                below.PressurePascals * std::exp(-gravity * LevelSpacingMeters / (dryGasConstant * meanVirtual));
            m_Levels.push_back(state(height, pressure));
        }
    }

    AtmosphereSample AtmosphereProfile::At(double heightMeters) const
    {
        const double position = std::clamp(heightMeters / LevelSpacingMeters, 0.0, static_cast<double>(m_Levels.size() - 1));
        const size_t lower = std::min(static_cast<size_t>(position), m_Levels.size() - 2);
        const double t = position - static_cast<double>(lower);
        const AtmosphereSample& a = m_Levels[lower];
        const AtmosphereSample& b = m_Levels[lower + 1];
        const auto mix = [t](double x, double y) {
            return x + (y - x) * t;
        };
        AtmosphereSample sample{};
        sample.TemperatureKelvin = mix(a.TemperatureKelvin, b.TemperatureKelvin);
        // 気圧は対数で補間する（高さに対してほぼ指数的に減るため）。
        sample.PressurePascals = std::exp(mix(std::log(a.PressurePascals), std::log(b.PressurePascals)));
        sample.DensityKilogramsPerCubicMeter = mix(a.DensityKilogramsPerCubicMeter, b.DensityKilogramsPerCubicMeter);
        sample.SpecificHumidity = mix(a.SpecificHumidity, b.SpecificHumidity);
        sample.ExnerFunction = Exner(sample.PressurePascals);
        sample.PotentialTemperatureKelvin = sample.TemperatureKelvin / sample.ExnerFunction;
        return sample;
    }

    ParcelAnalysis AtmosphereProfile::LiftSurfaceParcel() const
    {
        ParcelAnalysis analysis;
        const AtmosphereSample surface = m_Levels.front();
        const auto level = FindLiftingCondensationLevel(
            {m_Settings.SurfaceTemperatureCelsius, m_Settings.SurfaceRelativeHumidityPercent,
             m_Settings.SurfacePressureHectopascals});
        if (!level)
        {
            return analysis;
        }
        analysis.LiftingCondensationLevel = level->RiseMeters;

        const double gravity = Units::StandardGravity;
        const double heatCapacity = SubstanceDatabase::DryAirIsobaricHeatCapacity();
        const double vaporGasConstant = SubstanceDatabase::Get(SubstanceId::WaterVapor).SpecificGasConstant;
        // 正の浮力の判定に使う下限。混合層内では環境と空気塊が同じ乾燥断熱線に乗るため、丸め誤差を除く。
        constexpr double BuoyancyThreshold = 1.0e-4;

        double temperature = surface.TemperatureKelvin;
        double humidity = surface.SpecificHumidity;
        double pressure = surface.PressurePascals;
        bool aboveFreeConvection = false;
        for (size_t index = 1; index < m_Levels.size(); ++index)
        {
            const AtmosphereSample& environment = m_Levels[index];
            const double height = index * LevelSpacingMeters;
            // 空気塊は周囲と同じ気圧へ断熱膨張する。
            temperature *= std::pow(environment.PressurePascals / pressure, Kappa());
            pressure = environment.PressurePascals;
            // 過飽和分を凝結させ、潜熱で暖める（2 回の Newton 反復）。凝結物は落とす（擬似断熱）。
            for (int iteration = 0; iteration < 2; ++iteration)
            {
                const double saturation = SubstanceDatabase::SaturationSpecificHumidity(temperature, pressure);
                if (humidity <= saturation)
                {
                    break;
                }
                const double latent = SubstanceDatabase::LatentHeatOfVaporization(temperature);
                const double condensed = (humidity - saturation) /
                                         (1.0 + latent * latent * saturation /
                                                    (heatCapacity * vaporGasConstant * temperature * temperature));
                humidity -= condensed;
                temperature += latent * condensed / heatCapacity;
            }
            const double parcelVirtual = VirtualTemperature(temperature, humidity);
            const double environmentVirtual = VirtualTemperature(environment.TemperatureKelvin, environment.SpecificHumidity);
            const double buoyancy = gravity * (parcelVirtual - environmentVirtual) / environmentVirtual;

            if (!aboveFreeConvection)
            {
                if (height >= *analysis.LiftingCondensationLevel && buoyancy > BuoyancyThreshold)
                {
                    analysis.LevelOfFreeConvection = height - LevelSpacingMeters;
                    aboveFreeConvection = true;
                }
                else if (buoyancy < 0.0)
                {
                    analysis.ConvectiveInhibition += buoyancy * LevelSpacingMeters;
                }
                if (!aboveFreeConvection && height > m_Settings.TropopauseHeightMeters)
                {
                    break; // 対流圏で自由対流に達しない（安定成層）
                }
                continue;
            }
            if (buoyancy <= 0.0)
            {
                analysis.EquilibriumLevel = height;
                break;
            }
            analysis.ConvectiveAvailablePotentialEnergy += buoyancy * LevelSpacingMeters;
        }
        if (aboveFreeConvection && !analysis.EquilibriumLevel)
        {
            analysis.EquilibriumLevel = TopMeters;
        }
        if (!aboveFreeConvection)
        {
            analysis.ConvectiveInhibition = 0.0;
        }
        return analysis;
    }
}
