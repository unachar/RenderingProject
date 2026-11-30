#pragma once

#include "mattersettings.h"
#include "substancedatabase.h"

namespace Science
{
    struct PhaseProperties
    {
        double DensityKgM3 = 0.0;
        double SpecificHeatJPerKgK = 0.0;
        double ConductivityWPerMK = 0.0;
        double ExpansionPerK = 0.0;
    };

    struct SubstanceDefinition
    {
        std::string Id;
        double MolarMassKg = 0.0;
        double MeltingK = 0.0;
        double BoilingK = 0.0;
        double FusionJPerKg = 0.0;
        double VaporizationJPerKg = 0.0;
        double TriplePointPa = 0.0;
        double Emissivity = 0.0;
        std::array<PhaseProperties, 3> Phases;
        std::vector<SpeciesFraction> Composition;
    };

    PhaseProperties EvaluateProperties(const SubstanceDefinition& substance, const MatterSettings& settings,
                                       MatterState phase, double temperatureK, double pressurePa);
}
