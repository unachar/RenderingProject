#pragma once

#include <array>
#include <string>
#include <vector>

namespace Science
{
    enum class MatterState { Solid, Liquid, Gas };
    enum class MatterRole { Substance, GlobalEnvironment, LocalEnvironment };

    struct SpeciesFraction
    {
        std::string Id;
        double MassFraction = 1.0;
        int PhaseOverride = -1;
        bool operator==(const SpeciesFraction&) const = default;
    };

    // How the volume of a Gas entity enters the shared gas field.
    enum class GasVolumeMode
    {
        Initial, // The entity's gas fills its bounds at the start, inside a larger simulated region.
        Bounded, // The simulated region is the entity's bounds.
        Open,    // As Bounded, and gas may leave and enter through the region's faces.
        Emitter  // As Initial, and the entity keeps adding gas.
    };

    struct GasVolumeSettings
    {
        bool Enabled = true;
        GasVolumeMode Mode = GasVolumeMode::Initial;
        double DomainScale = 2.0; // Simulated region = entity bounds × this scale.
        bool OpenBoundary = true; // The faces of the simulated region exchange gas with the environment.
        int Resolution = 24;      // Cells along the longest axis of the shared field.
        double EmissionKgPerS = 0.0;
        double ParticleRadiusM = 10e-6; // Suspended condensate, for settling and extinction.
        double BudgetMilliseconds = 8.0; // CPU time per frame for the field.

        bool operator==(const GasVolumeSettings&) const = default;
    };

    struct MatterSettings
    {
        MatterRole Role = MatterRole::Substance;
        MatterState InitialState = MatterState::Solid;
        std::string Substance = "Iron";
        std::vector<SpeciesFraction> Composition;
        double TemperatureK = 293.15;
        double PressurePa = 101325.0;
        double MassKg = 0.0;
        double VolumeM3 = 0.0;
        double DensityKgM3 = 0.0;
        double SpecificHeatJPerKgK = 0.0;
        double ConductivityWPerMK = 0.0;
        double ExpansionPerK = 0.0;
        double MeltingK = 0.0;
        double BoilingK = 0.0;
        double FusionJPerKg = 0.0;
        double VaporizationJPerKg = 0.0;
        double Emissivity = 0.0;
        double HeatingW = 0.0;
        double ConvectionWPerM2K = 8.0;
        bool Thermal = true;
        bool PhaseTransition = true;
        bool Interaction = true;
        double DiffusivityM2PerS = -1.0;
        bool Chemistry = true;
        bool RenderSurface = true;
        double ThermalEmissionGain = 1.0;
        double RelativeHumidity = 0.5;
        double OxygenMoleFraction = 0.2095;
        double SolarWPerM2 = 0.0;
        double AltitudeM = 0.0;
        double GroundTemperatureK = 293.15;
        std::array<double, 3> GravityMPerS2{0.0, -9.80665, 0.0};
        std::array<double, 3> WindMPerS{};
        double LapseRateKPerKm = 6.5; // Environment: temperature decrease with height.
        double TimeScale = 1.0;       // Scene environment: physical seconds per real second.
        GasVolumeSettings GasVolume;

        bool operator==(const MatterSettings&) const = default;
    };
}
