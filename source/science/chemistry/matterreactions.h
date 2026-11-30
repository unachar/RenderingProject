#pragma once

#include "reactionkinetics.h"
#include "science/matter/mattersettings.h"

namespace Science
{
    struct SubstanceDefinition;

    struct ReactionTerm
    {
        const SubstanceDefinition* Species = nullptr;
        MatterState Phase = MatterState::Solid;
        double Coefficient = 1.0;
        double Order = 1.0;
    };

    struct MatterReaction
    {
        std::vector<ReactionTerm> Reactants;
        std::vector<ReactionTerm> Products;
        ReactionTerm Catalyst;
        ArrheniusRate Forward;
        ArrheniusRate Reverse;
        double HeatJPerMole = 0.0;
        double MinimumTemperatureK = 0.0;
        double MinimumPressurePa = 0.0;
        double PressureExponent = 0.0;
    };

    const std::vector<MatterReaction>& MatterReactions();
}
