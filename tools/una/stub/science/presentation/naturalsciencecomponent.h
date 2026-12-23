#pragma once
#include "ecs.h"
#include "science/matter/mattersimulation.h"
namespace Science
{
    struct NaturalScienceComponent
    {
        bool Enabled = false, LaboratoryDisplay = false;
    };
}
