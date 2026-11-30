#pragma once

#include "substances.h"

#include <array>
#include <cstddef>

// Specific enthalpy of one species as a function of temperature, shared by every NaturalScience model.
// Each phase is a straight line h(T) = StartJPerKg + (T - StartK) * SpecificHeat. Bodies, environments and
// gas field cells use the same lines, so moving mass between them also moves the same energy per kilogram.
namespace Science
{
    // The reference enthalpy is zero at 0 K in the first supported phase.
    // Adjacent phases have a shared temperature at the transition and distinct enthalpies.
    struct PhaseInterval
    {
        MatterState Phase;
        double StartK;
        double EndK;
        double StartJPerKg;
        double SpecificHeat;
    };

    struct PhaseCurve
    {
        std::array<PhaseInterval, 3> Intervals{};
        std::size_t Count = 0;
    };

    constexpr double StandardPressurePa = 101325.0;
    constexpr double GasConstant = 8.314462618;

    // Without phase transitions the curve holds one line of the full curve, so its enthalpy reference stays the same.
    PhaseCurve BuildCurve(const SubstanceDefinition& material, const MatterSettings& settings, double pressurePa);
    const PhaseInterval& IntervalAt(const PhaseCurve& curve, double temperatureK, bool upper);
    const PhaseInterval* FindInterval(const PhaseCurve& curve, MatterState phase);
    double SpecificEnthalpy(const PhaseInterval& interval, double temperatureK);

    // Saturation vapor pressure [Pa] from the Clausius–Clapeyron relation. Returns 0 without vapor data.
    double SaturationPressure(const SubstanceDefinition& material, double temperatureK);

    // Mass fractions of humid air: dry air with the given oxygen mole fraction, plus water vapor at the
    // relative humidity over liquid water.
    std::vector<SpeciesFraction> HumidAirComposition(double temperatureK, double pressurePa, double relativeHumidity,
                                                     double oxygenMoleFraction);
}
