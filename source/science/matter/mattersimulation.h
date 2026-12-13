#pragma once

#include "ecs.h"
#include <DirectXCollision.h>
#include <array>
#include <string>
#include <string_view>
#include <vector>

namespace Science
{
    struct MatterSpeciesSample
    {
        std::string_view Id;
        double MassKg = 0.0;
        std::array<double, 3> PhaseMassKg{};
    };

    struct MatterSample
    {
        double TemperatureK = 0.0;
        double PressurePa = 0.0;
        double MassKg = 0.0;
        double VolumeM3 = 0.0;
        double DensityKgM3 = 0.0;
        double EnthalpyJ = 0.0;
        double HeatFlowW = 0.0;
        double ReactionRateMolPerS = 0.0;
        double Emissivity = 0.0;
        std::array<double, 3> PhaseMassKg{};
        std::vector<MatterSpeciesSample> Species;
    };

    struct MatterBalance
    {
        double MassResidualKg = 0.0;
        double EnthalpyResidualJ = 0.0;
        double ExternalHeatJ = 0.0;
        double ExternalMassKg = 0.0; // Gas emitted by emitters minus condensate that settled out of the gas field.
        double ReactionSourceJ = 0.0;
        double DroppedSeconds = 0.0; // Physical time skipped because a frame could not afford more steps.
    };

    class GasField;
    struct MatterSettings;

    class MatterSimulation
    {
      public:
        static void Update(double frameSeconds, bool playing);
        // Latest snapshot for the live entity; nullptr until this generation is sampled.
        static const MatterSample* Sample(EntityID entity);
        static const MatterBalance& LastBalance();
        // Saturation vapor pressure [Pa] the simulation uses for a substance preset. 0 without vapor data.
        static double SaturationPressure(const std::string& substance, double temperatureK);
        // The shared field of Gas entities, or nullptr while none is simulated.
        static const GasField* SceneGasField();
        // True when the entity's gas is simulated in the shared field rather than as one uniform body.
        static bool UsesGasField(const MatterSettings& settings);
        // World box of a gas-volume entity and the region it spreads into (Initial / Emitter use the domain scale).
        // False when the entity is not a gas volume.
        static bool GasVolumeBounds(EntityID entity, DirectX::BoundingBox& volume, DirectX::BoundingBox& domain);
    };
}
