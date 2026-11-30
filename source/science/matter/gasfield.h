#pragma once

#include "phasecurve.h"
#include "science/core/fieldslice.h"

#include <DirectXCollision.h>
#include <array>
#include <cstddef>
#include <vector>

// Spatially resolved gas for NaturalScience entities whose matter state is Gas.
//
// One field covers every gas volume of the scene, so different gases mix where they meet. Cells hold
//   - the mass density of each species in the gas phase and as suspended condensate [kg/m³],
//   - the static energy density, enthalpy plus gravitational potential energy [J/m³],
//   - face-centered velocities on a MAC grid [m/s].
// Mass and energy move with conservative donor-cell fluxes, so their totals change only through boundaries,
// sources and couplings. Velocities follow the Boussinesq approximation: buoyancy from the ideal-gas density and
// condensate loading, then a pressure projection to a divergence-free flow. Adiabatic cooling of rising gas comes
// from conserving the static energy. Condensation and evaporation use saturation adjustment in each cell.
namespace Science
{
    struct GasFieldSpecies
    {
        const SubstanceDefinition* Definition = nullptr;
        PhaseInterval Vapor{};    // Same enthalpy line as in bodies and environments.
        PhaseCurve Condensate;    // Solid and liquid lines when the species can condense.
        bool Condensable = false;
        double CondensateDensityKgM3 = 0.0;
    };

    // Gas surrounding the field. Its temperature falls with height at the lapse rate, and the pressure is hydrostatic.
    struct GasFieldEnvironment
    {
        std::vector<double> MoleFractions; // Per field species.
        double TemperatureK = 293.15;      // At ReferenceHeightM.
        double PressurePa = StandardPressurePa;
        double ReferenceHeightM = 0.0;
        double LapseRateKPerM = 0.0;
        std::array<double, 3> GravityMPerS2{0.0, -9.80665, 0.0};
        std::array<double, 3> WindMPerS{};
    };

    // A region that an entity fills at the start, and feeds continuously when it emits.
    struct GasFieldSource
    {
        DirectX::BoundingBox Bounds;
        std::vector<double> MassFractions; // Per field species, gas phase.
        double TemperatureK = 293.15;
        double EmissionKgPerS = 0.0;
    };

    struct GasFieldDescription
    {
        DirectX::BoundingBox Domain;
        int Resolution = 24; // Cells along the longest axis.
        bool OpenBoundary = true;
        double ParticleRadiusM = 10e-6;
        double DiffusivityM2PerS = 2e-5;
        std::vector<const SubstanceDefinition*> Species;
        GasFieldEnvironment Environment;
        std::vector<GasFieldSource> Sources;
    };

    // Gas contents of the cells that overlap a box, used to couple bodies to the field.
    struct GasFieldPatch
    {
        std::vector<std::size_t> Cells;
        std::vector<double> SpeciesMassKg; // Gas phase.
        std::vector<double> CondensateMassKg; // Suspended condensate; bodies do not exchange it.
        double EnthalpyJ = 0.0;
        double VolumeM3 = 0.0;
        double PressurePa = 0.0;
        double TemperatureK = 0.0;
    };

    struct GasFieldDiagnostics
    {
        double MassKg = 0.0;
        double EnergyJ = 0.0;
        // Changes since the field was built, by cause.
        double BoundaryMassKg = 0.0;
        double BoundaryEnergyJ = 0.0;
        double SourceMassKg = 0.0;
        double SourceEnergyJ = 0.0;
        double PrecipitationMassKg = 0.0; // Condensate that settled out through an open bottom.
        double PrecipitationEnergyJ = 0.0;
        double CouplingMassKg = 0.0;       // Exchanges with bodies inside the field.
        double CouplingEnergyJ = 0.0;
        double MassErrorKg = 0.0;   // Total minus the initial total and every listed change.
        double EnergyErrorJ = 0.0;
        double SimulatedSeconds = 0.0;
        double DroppedSeconds = 0.0; // Time skipped because the step budget ran out.
        double StepSeconds = 0.0;
        double MaximumSpeedMPerS = 0.0;
        double CondensateKg = 0.0;
    };

    enum class GasFieldView
    {
        Temperature,
        Pressure,
        Density,
        Speed,
        RelativeHumidity,
        Condensate,
        IceFraction,
        Species,
        Count
    };

    class GasField
    {
      public:
        bool Build(const GasFieldDescription& description);
        void Clear();
        bool Valid() const { return m_Count > 0; }

        // Advances by the given physical time with stable substeps, within the CPU budget.
        // The environment may change between calls (a bounded environment warms or gains vapor).
        // Flows through open boundaries are added to the out-parameters, as gas-phase mass and enthalpy.
        void Advance(double seconds, double budgetMilliseconds, const GasFieldEnvironment& environment,
                     std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ);

        GasFieldPatch Gather(const DirectX::BoundingBox& bounds) const;
        // Adds the changes of an exchange with a body. Returns the gravitational potential energy the added mass
        // brings into the field [J]; bodies do not track it.
        double Scatter(const GasFieldPatch& patch, const std::vector<double>& speciesDeltaKg, double enthalpyDeltaJ);

        const DirectX::BoundingBox& Domain() const { return m_Domain; }
        const std::vector<GasFieldSpecies>& Species() const { return m_Species; }
        const GasFieldDiagnostics& Diagnostics() const { return m_Diagnostics; }
        // Recomputes the totals and conservation errors after couplings changed the cells.
        void RefreshDiagnostics() { UpdateDiagnostics(); }
        std::array<int, 3> Cells() const { return {m_Nx, m_Ny, m_Nz}; }
        double CellMeters() const { return m_Cell; }

        // Vertical slice through the domain center (x–y plane at the middle z).
        FieldSlice Slice(GasFieldView view, std::size_t species = 0) const;

        // Extinction coefficient of suspended condensate [1/m] for each cell, x fastest.
        void CondensateExtinction(std::vector<float>& values) const;

      private:
        struct CellState
        {
            double TemperatureK;
            double MeltFraction; // Fraction of condensate on the liquid side at a melting plateau.
        };

        std::size_t Index(int x, int y, int z) const { return (static_cast<std::size_t>(z) * m_Ny + y) * m_Nx + x; }
        std::size_t FaceX(int x, int y, int z) const { return (static_cast<std::size_t>(z) * m_Ny + y) * (m_Nx + 1) + x; }
        std::size_t FaceY(int x, int y, int z) const { return (static_cast<std::size_t>(z) * (m_Ny + 1) + y) * m_Nx + x; }
        std::size_t FaceZ(int x, int y, int z) const { return (static_cast<std::size_t>(z) * m_Ny + y) * m_Nx + x; }
        DirectX::XMFLOAT3 CellCenter(int x, int y, int z) const;
        double Potential(double height) const;   // Gravitational potential per kilogram [J/kg].
        double HeightOfLayer(int y) const;

        double CellEnthalpy(std::size_t cell, double temperatureK, bool upper) const;
        CellState Solve(std::size_t cell) const;
        double CellPressure(int y) const;
        double EnvironmentTemperature(double height) const;
        double EnvironmentPressure(double height) const;
        void BuildGhosts();

        double StableStep() const;
        void Substep(double dt, std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ);
        void Emit(double dt);
        void TransportScalars(double dt, std::vector<double>& boundarySpeciesKg, double& boundaryEnthalpyJ);
        void Diffuse(double dt);
        void Settle(double dt);
        void AdjustSaturation();
        void UpdateTemperatures();
        void AdvectVelocity(double dt);
        void ApplyBuoyancy(double dt);
        void Project(double dt);
        void UpdateDiagnostics();

        double SampleFace(const std::vector<double>& face, int axis, double x, double y, double z) const;

        DirectX::BoundingBox m_Domain;
        DirectX::XMFLOAT3 m_Origin{};
        int m_Nx = 0, m_Ny = 0, m_Nz = 0;
        std::size_t m_Count = 0;
        double m_Cell = 1.0;
        bool m_Open = true;
        double m_ParticleRadius = 10e-6;
        double m_Diffusivity = 2e-5;
        std::vector<GasFieldSpecies> m_Species;
        GasFieldEnvironment m_Environment;
        std::vector<GasFieldSource> m_Sources;
        std::vector<std::vector<std::size_t>> m_SourceCells;

        std::vector<std::vector<double>> m_Gas;        // [species][cell]
        std::vector<std::vector<double>> m_Condensate; // [species][cell]
        std::vector<double> m_Energy;                  // Static energy density [J/m³].
        std::vector<double> m_Temperature;
        std::vector<double> m_MeltFraction;
        std::vector<double> m_U, m_V, m_W;             // Face velocities.
        std::vector<double> m_Pressure;                // Kinematic pressure of the projection [m²/s²].
        std::vector<double> m_Buoyancy;                // Relative density excess, per cell.

        // Environment state in each layer, used as ghost cells of open boundaries.
        std::vector<std::vector<double>> m_GhostGas;   // [species][layer]
        std::vector<double> m_GhostEnergy;
        std::vector<double> m_GhostTemperature;

        double m_InitialMass = 0.0;
        double m_InitialEnergy = 0.0;
        double m_Accumulator = 0.0;
        GasFieldDiagnostics m_Diagnostics;
    };
}
