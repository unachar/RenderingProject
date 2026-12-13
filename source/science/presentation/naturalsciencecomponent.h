#pragma once

#include "science/core/scienceengine.h"
#include "science/matter/mattersettings.h"
#include <cstdint>

namespace Science
{
    struct NaturalOpticsSettings
    {
        float BlackbodyKelvin = 5800.0f;
        float DispersionIncidenceDegrees = 45.0f;
        float OxideNanometers = 200.0f;
        float FilmStartNanometers = 0.0f;
        float FilmEndNanometers = 1200.0f;
        float FilmIndex = 1.33f;
        float FilmAmbientIndex = 1.0f;
        float FilmSubstrateIndex = 1.0f;
        float FilmSubstrateExtinction = 0.0f;
        float FilmIncidenceDegrees = 0.0f;
        int FilmPolarization = 0;
        float FilmDisplayGain = 3.0f;
        bool CausticMeshReceiver = false;
        float CausticAmplitudeMillimeters = 3.0f;
        float CausticDepthMeters = 0.6f;
        float CausticCellMeters = 0.02f;
        float CausticWaterIndex = 1.333f;
        int CausticCells = 48;
        int CausticPhotons = 2;
        float CausticWaveSpeed = 1.0f;
        float MirageExcessKelvin = 15.0f;
        float MirageScaleMeters = 0.5f;
        float MirageEyeMeters = 1.6f;
        float MirageDistanceMeters = 1500.0f;
        float MirageLinearGradient = 0.0f;

        bool operator==(const NaturalOpticsSettings&) const = default;
    };

    struct NaturalTransportSettings
    {
        int CellsX = 64;
        int CellsY = 48;
        int CellsZ = 64;
        float CellMeters = 100.0f;
        float TimeStepSeconds = 5.0f;
        float Diffusivity = 50.0f;
        int Steps = 20;
        float AngularSpeed = 0.002f;
        float VerticalSpeed = 0.5f;
        float RadiusCells = 6.0f;

        bool operator==(const NaturalTransportSettings&) const = default;
    };

    struct NaturalScienceComponent
    {
        bool Enabled = true;
        bool LaboratoryDisplay = false;
        uint64_t RuntimeInstance = 0;
        MatterSettings Matter;
        SceneSimulationSettings Simulation;
        NaturalOpticsSettings Optics;
        NaturalTransportSettings Transport;
    };
}
