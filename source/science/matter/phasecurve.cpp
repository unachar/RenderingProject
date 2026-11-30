#include "pch.h"

#include "phasecurve.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace Science
{
    namespace
    {
        double Setting(double overrideValue, double preset)
        {
            return overrideValue > 0.0 ? overrideValue : preset;
        }

        double SaturationTemperature(double referenceK, double referencePa, double pressurePa,
                                     double latentHeat, double molarMass)
        {
            if (referenceK <= 0.0 || latentHeat <= 0.0 || molarMass <= 0.0)
            {
                return referenceK;
            }
            const double inverseK = 1.0 / referenceK - (8.314462618 / (latentHeat * molarMass)) *
                std::log(pressurePa / referencePa);
            return inverseK > 0.0 ? 1.0 / inverseK : std::numeric_limits<double>::infinity();
        }
    }

    // Saturation vapor pressure [Pa] from the Clausius–Clapeyron relation. The latent heat varies linearly
    // with temperature (Kirchhoff's law with constant phase heat capacities). The liquid branch is referenced
    // to the normal boiling point, and the solid branch to the triple point. Returns 0 without vapor data.
    double SaturationPressure(const SubstanceDefinition& material, double temperatureK)
    {
        const double molarMass = material.MolarMassKg;
        const double gasHeat = material.Phases[static_cast<std::size_t>(MatterState::Gas)].SpecificHeatJPerKgK;
        const double liquidHeat = material.Phases[static_cast<std::size_t>(MatterState::Liquid)].SpecificHeatJPerKgK;
        const double solidHeat = material.Phases[static_cast<std::size_t>(MatterState::Solid)].SpecificHeatJPerKgK;
        if (molarMass <= 0.0 || gasHeat <= 0.0 || liquidHeat <= 0.0 || material.BoilingK <= 0.0 ||
            material.VaporizationJPerKg <= 0.0 || !(temperatureK > 0.0))
        {
            return 0.0;
        }
        const auto branch = [&](double referenceK, double referencePa, double latentAtReference, double condensedHeat) {
            const double deltaHeat = gasHeat - condensedHeat;
            const double exponent =
                -(molarMass / GasConstant) * (latentAtReference - deltaHeat * referenceK) * (1.0 / temperatureK - 1.0 / referenceK) +
                (deltaHeat * molarMass / GasConstant) * std::log(temperatureK / referenceK);
            return referencePa * std::exp(std::clamp(exponent, -700.0, 700.0));
        };
        const bool hasSolidBranch = material.TriplePointPa > 0.0 && material.MeltingK > 0.0 &&
            material.FusionJPerKg > 0.0 && solidHeat > 0.0;
        if (hasSolidBranch && temperatureK < material.MeltingK)
        {
            const double vaporizationAtTriplePoint =
                material.VaporizationJPerKg + (gasHeat - liquidHeat) * (material.MeltingK - material.BoilingK);
            return branch(material.MeltingK, material.TriplePointPa, vaporizationAtTriplePoint + material.FusionJPerKg,
                solidHeat);
        }
        return branch(material.BoilingK, StandardPressurePa, material.VaporizationJPerKg, liquidHeat);
    }

    PhaseCurve BuildCurve(const SubstanceDefinition& material, const MatterSettings& settings, double pressurePa)
    {
        const double fusion = Setting(settings.FusionJPerKg, material.FusionJPerKg);
        const double evaporation = Setting(settings.VaporizationJPerKg, material.VaporizationJPerKg);
        const double melting = Setting(settings.MeltingK, material.MeltingK);
        const double boiling = SaturationTemperature(Setting(settings.BoilingK, material.BoilingK),
            StandardPressurePa, pressurePa, evaporation, material.MolarMassKg);

        PhaseCurve curve;
        const auto add = [&](MatterState phase, double startK, double latentJPerKg) {
            if (curve.Count == curve.Intervals.size())
            {
                return;
            }
            const double specificHeat = EvaluateProperties(material, settings, phase, 293.15, pressurePa).SpecificHeatJPerKgK;
            if (specificHeat <= 0.0)
            {
                return;
            }
            double startJPerKg = 0.0;
            if (curve.Count != 0)
            {
                auto& previous = curve.Intervals[curve.Count - 1];
                previous.EndK = startK;
                startJPerKg = previous.StartJPerKg +
                    (previous.EndK - previous.StartK) * previous.SpecificHeat + latentJPerKg;
            }
            curve.Intervals[curve.Count++] =
                {phase, startK, std::numeric_limits<double>::infinity(), startJPerKg, specificHeat};
        };

        if (!settings.PhaseTransition)
        {
            // Keep the enthalpy reference of the full phase curve, so the same species carries the same
            // energy per kilogram in bodies with and without phase transitions.
            MatterSettings full = settings;
            full.PhaseTransition = true;
            const PhaseCurve reference = BuildCurve(material, full, pressurePa);
            for (std::size_t index = 0; index < reference.Count; ++index)
            {
                const auto& interval = reference.Intervals[index];
                if (interval.Phase == settings.InitialState)
                {
                    curve.Intervals[0] = {interval.Phase, interval.StartK, std::numeric_limits<double>::infinity(),
                                          interval.StartJPerKg, interval.SpecificHeat};
                    curve.Count = 1;
                    return curve;
                }
            }
            add(settings.InitialState, 0.0, 0.0);
        }
        else if (material.TriplePointPa > 0.0 && pressurePa < material.TriplePointPa && melting > 0.0)
        {
            const double sublimation = fusion + evaporation;
            const double depositionK = SaturationTemperature(melting, material.TriplePointPa, pressurePa,
                sublimation, material.MolarMassKg);
            add(MatterState::Solid, 0.0, 0.0);
            if (depositionK > 0.0 && std::isfinite(depositionK))
            {
                add(MatterState::Gas, depositionK, sublimation);
            }
        }
        else
        {
            if (melting > 0.0 && fusion > 0.0)
            {
                add(MatterState::Solid, 0.0, 0.0);
                add(MatterState::Liquid, melting, fusion);
            }
            if (boiling > melting && evaporation > 0.0 && std::isfinite(boiling))
            {
                if (curve.Count == 0)
                {
                    add(MatterState::Liquid, 0.0, 0.0);
                }
                add(MatterState::Gas, boiling, evaporation);
            }
            if (curve.Count == 0)
            {
                add(settings.InitialState, 0.0, 0.0);
            }
        }
        return curve;
    }

    const PhaseInterval& IntervalAt(const PhaseCurve& curve, double temperatureK, bool upper)
    {
        std::size_t index = 0;
        while (index + 1 < curve.Count)
        {
            const double end = curve.Intervals[index].EndK;
            if (temperatureK < end || (temperatureK == end && !upper))
            {
                break;
            }
            ++index;
        }
        return curve.Intervals[index];
    }

    double SpecificEnthalpy(const PhaseInterval& interval, double temperatureK)
    {
        return interval.StartJPerKg + (temperatureK - interval.StartK) * interval.SpecificHeat;
    }

    const PhaseInterval* FindInterval(const PhaseCurve& curve, MatterState phase)
    {
        const auto end = curve.Intervals.begin() + curve.Count;
        const auto found = std::find_if(curve.Intervals.begin(), end,
            [&](const PhaseInterval& interval) { return interval.Phase == phase; });
        return found == end ? nullptr : &*found;
    }

    std::vector<SpeciesFraction> HumidAirComposition(double temperatureK, double pressurePa, double relativeHumidity,
                                                     double oxygenMoleFraction)
    {
        temperatureK = std::clamp(temperatureK, 1.0, 30000.0);
        pressurePa = std::clamp(pressurePa, 1.0, 1e9);
        double vapor = 0.0;
        if (const auto* water = SubstanceDatabase::FindMatterPreset("H2O"))
        {
            vapor = std::clamp(relativeHumidity, 0.0, 1.0) * SaturationPressure(*water, temperatureK) / pressurePa;
            vapor = std::clamp(vapor, 0.0, 0.99);
        }
        // Dry-air mole fractions besides oxygen (U.S. Standard Atmosphere 1976; CO2 updated to 420 ppm).
        constexpr double ArgonMoleFraction = 0.00934;
        constexpr double CarbonDioxideMoleFraction = 0.00042;
        const double oxygen = std::clamp(oxygenMoleFraction, 0.0, 1.0);
        const double traceScale = (std::min)(1.0, (1.0 - oxygen) / (ArgonMoleFraction + CarbonDioxideMoleFraction));
        const double argon = ArgonMoleFraction * traceScale;
        const double carbonDioxide = CarbonDioxideMoleFraction * traceScale;
        const double nitrogen = (std::max)(0.0, 1.0 - oxygen - argon - carbonDioxide);
        const std::array<std::pair<const char*, double>, 5> moles{{
            {"Nitrogen", nitrogen * (1.0 - vapor)},
            {"Oxygen", oxygen * (1.0 - vapor)},
            {"Argon", argon * (1.0 - vapor)},
            {"CarbonDioxide", carbonDioxide * (1.0 - vapor)},
            {"H2O", vapor}}};
        std::vector<SpeciesFraction> result;
        for (const auto& [id, moleFraction] : moles)
        {
            const auto* definition = SubstanceDatabase::FindMatterPreset(id);
            if (definition && moleFraction > 0.0)
            {
                result.push_back({id, moleFraction * definition->MolarMassKg, -1});
            }
        }
        return result;
    }
}
