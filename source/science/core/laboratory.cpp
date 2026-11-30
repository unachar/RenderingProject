#include "laboratory.h"

#include "science/core/unitsystem.h"
#include "science/gpu/computesolver.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double Day = 86400.0;
        constexpr int FieldCells = ComputeSolver::ElectricGridSide;
        constexpr int MaxFieldStepsPerUpdate = 200;
        constexpr int MaxErosionStepsPerUpdate = 20;
        constexpr double PlasmaTimeStep = 0.05;

        float Bounded(float value, float fallback, float low, float high)
        {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        }

        // 地形の初期形：重ねた正弦波の丘（決定的）
        double InitialTerrain(int x, int y, int size)
        {
            const double u = static_cast<double>(x) / size;
            const double v = static_cast<double>(y) / size;
            const double ridge = 18.0 * std::exp(-std::pow((u - 0.5) * 4.0, 2.0) - std::pow((v - 0.5) * 3.0, 2.0));
            const double ripples = 2.0 * std::sin(Units::Pi * 6.0 * u) * std::sin(Units::Pi * 5.0 * v) +
                                   1.0 * std::sin(Units::Pi * 13.0 * u + 1.3) * std::cos(Units::Pi * 11.0 * v);
            return std::max(0.0, ridge + ripples + 3.0);
        }
    }

    void LaboratorySettings::Validate()
    {
        ErosionCells = std::clamp(ErosionCells / 32 * 32, 64, 256);
        ErosionStepsPerSecond = Bounded(ErosionStepsPerSecond, 20.0f, 0.0f, 200.0f);
        TalusAngleDegrees = Bounded(TalusAngleDegrees, 33.0f, 5.0f, 80.0f);
        RainMillimetersPerStep = Bounded(RainMillimetersPerStep, 2.0f, 0.0f, 50.0f);
        SedimentCapacity = Bounded(SedimentCapacity, 0.05f, 0.0f, 1.0f);
        ErosionCellMeters = Bounded(ErosionCellMeters, 1.0f, 0.1f, 20.0f);
        ThermalErosionRate = Bounded(ThermalErosionRate, 0.5f, 0.0f, 0.5f);
        ErosionEvaporationFraction = Bounded(ErosionEvaporationFraction, 0.02f, 0.0f, 1.0f);
        ErosionFraction = Bounded(ErosionFraction, 0.3f, 0.0f, 1.0f);
        DepositionFraction = Bounded(DepositionFraction, 0.3f, 0.0f, 1.0f);
        FieldStepsPerSecond = std::clamp(FieldStepsPerSecond, 0, 6000);
        SourceFrequencyGigahertz = Bounded(SourceFrequencyGigahertz, 10.0f, 1.0f, 60.0f);
        FieldCellMillimeters = Bounded(FieldCellMillimeters, 1.0f, 0.1f, 3.0f);
        PlasmaTimePerSecond = Bounded(PlasmaTimePerSecond, 5.0f, 0.0f, 100.0f);
        PlasmaPerturbation = Bounded(PlasmaPerturbation, 0.01f, 0.0f, 0.2f);
        PlasmaCells = std::clamp(PlasmaCells, 16, 256);
        PlasmaParticles = std::clamp(PlasmaParticles, 1024, 100000);
        PlasmaMode = std::clamp(PlasmaMode, 1, PlasmaCells / 2);
        GravityDaysPerSecond = Bounded(GravityDaysPerSecond, 10.0f, 0.0f, 3650.0f);
        GravityMaxStepHours = Bounded(GravityMaxStepHours, 6.0f, 0.25f, 24.0f);
        GrowthHoursPerSecond = Bounded(GrowthHoursPerSecond, 0.5f, 0.0f, 24.0f);
    }

    ErosionSimulation::ErosionSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void ErosionSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.ErosionEnabled)
        {
            m_QueuedSeconds = 0.0;
            return;
        }
        m_QueuedSeconds += wallSeconds;
        if (m_Job.Pending())
        {
            return;
        }
        const LaboratorySettings settings = m_Settings;
        const double seconds = m_QueuedSeconds;
        const bool reset = m_ResetRequested;
        m_Job.Start([this, settings, seconds, reset] {
            return Solve(settings, seconds, reset);
        });
        m_QueuedSeconds = 0.0;
        m_ResetRequested = false;
    }

    void ErosionSimulation::PublishCompleted()
    {
        m_Job.Publish(m_Latest);
    }

    void ErosionSimulation::WaitForIdle()
    {
        m_Job.WaitForIdle();
    }

    ErosionSimulation::Snapshot ErosionSimulation::Solve(const LaboratorySettings& settings, double seconds, bool reset)
    {
        if (reset || m_Terrain.Width() != settings.ErosionCells || m_TerrainCellMeters != settings.ErosionCellMeters)
        {
            const int size = settings.ErosionCells;
            m_TerrainCellMeters = settings.ErosionCellMeters;
            m_Terrain = TerrainErosion(size, size, m_TerrainCellMeters);
            for (int y = 0; y < size; ++y)
            {
                for (int x = 0; x < size; ++x)
                {
                    m_Terrain.SetHeight(x, y, InitialTerrain(x, y, size));
                }
            }
            m_InitialVolume = m_Terrain.TotalVolume();
            m_PendingSteps = 0.0;
            m_Steps = 0;
        }
        ErosionSettings erosion;
        erosion.TalusAngleDegrees = settings.TalusAngleDegrees;
        erosion.RainMetersPerStep = settings.RainMillimetersPerStep * 1.0e-3;
        erosion.SedimentCapacity = settings.SedimentCapacity;
        erosion.CellMeters = settings.ErosionCellMeters;
        erosion.ThermalRate = settings.ThermalErosionRate;
        erosion.EvaporationFraction = settings.ErosionEvaporationFraction;
        erosion.ErosionFraction = settings.ErosionFraction;
        erosion.DepositionFraction = settings.DepositionFraction;
        m_PendingSteps += seconds * settings.ErosionStepsPerSecond;
        const int steps = std::min(static_cast<int>(m_PendingSteps), MaxErosionStepsPerUpdate);
        m_PendingSteps = std::min(m_PendingSteps - steps, 1.0); // 追いつけない分は捨てる
        for (int step = 0; step < steps; ++step)
        {
            m_Terrain.HydraulicStep(erosion);
            m_Terrain.ThermalStep(erosion);
            ++m_Steps;
        }
        double relativeVolumeChange = 0.0;
        if (m_InitialVolume > 0.0)
        {
            relativeVolumeChange = m_Terrain.TotalVolume() / m_InitialVolume - 1.0;
        }
        return {m_Terrain.HeightSlice(), m_Terrain.WaterSlice(), relativeVolumeChange, m_Terrain.MaxSlopeDegrees(), m_Steps};
    }

    FieldSimulation::FieldSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void FieldSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.ElectromagneticEnabled && !m_Settings.PlasmaEnabled)
        {
            m_QueuedWallSeconds = 0.0;
            return;
        }
        m_QueuedWallSeconds += wallSeconds;
        if (m_Job.Pending())
        {
            return;
        }
        const LaboratorySettings settings = m_Settings;
        const double seconds = m_QueuedWallSeconds;
        const bool reset = m_ResetRequested;
        m_Job.Start([this, settings, seconds, reset] {
            return Solve(settings, seconds, reset);
        });
        m_QueuedWallSeconds = 0.0;
        m_ResetRequested = false;
    }

    void FieldSimulation::PublishCompleted()
    {
        m_Job.Publish(m_Latest);
    }

    void FieldSimulation::WaitForIdle()
    {
        m_Job.WaitForIdle();
    }

    FieldSimulation::Snapshot FieldSimulation::Solve(const LaboratorySettings& settings, double wallSeconds, bool reset)
    {
        const double fieldCellMeters = settings.FieldCellMillimeters * 1.0e-3;
        if (reset || m_FieldCellMillimeters != settings.FieldCellMillimeters)
        {
            m_Field = ElectromagneticField(FieldCells, FieldCells, fieldCellMeters);
            m_FieldCellMillimeters = settings.FieldCellMillimeters;
            m_PendingFieldSteps = 0.0;
            m_ElectricNeedsReset = true;
        }
        if (reset || m_PlasmaCells != settings.PlasmaCells || m_PlasmaParticles != settings.PlasmaParticles ||
            m_PlasmaMode != settings.PlasmaMode || m_PlasmaPerturbation != settings.PlasmaPerturbation)
        {
            m_Plasma = ElectrostaticPlasma(settings.PlasmaCells, settings.PlasmaParticles, 2.0 * Units::Pi);
            m_Plasma.Perturb(settings.PlasmaPerturbation, settings.PlasmaMode);
            m_PlasmaCells = settings.PlasmaCells;
            m_PlasmaParticles = settings.PlasmaParticles;
            m_PlasmaMode = settings.PlasmaMode;
            m_PlasmaPerturbation = settings.PlasmaPerturbation;
            m_PlasmaTime = 0.0;
        }
        Snapshot snapshot;
        if (settings.ElectromagneticEnabled)
        {
            m_PendingFieldSteps += wallSeconds * settings.FieldStepsPerSecond;
            const int steps = std::min(static_cast<int>(m_PendingFieldSteps), MaxFieldStepsPerUpdate);
            m_PendingFieldSteps = std::min(m_PendingFieldSteps - steps, 1.0);
            const double frequencyHz = settings.SourceFrequencyGigahertz * 1.0e9;
            if (m_TryGpuElectric)
            {
                m_TryGpuElectric = ComputeSolver::AdvanceElectricField(steps, fieldCellMeters, frequencyHz,
                                                                      m_ElectricNeedsReset, snapshot.Electric,
                                                                      snapshot.ElectricSeconds, snapshot.ElectricEnergy);
                m_ElectricNeedsReset = false;
            }
            snapshot.ElectricOnGpu = m_TryGpuElectric;
            if (!snapshot.ElectricOnGpu)
            {
                const double omega = 2.0 * Units::Pi * frequencyHz;
                for (int step = 0; step < steps; ++step)
                {
                    m_Field.AddSoftSource(FieldCells / 3, FieldCells / 2, std::sin(omega * m_Field.TimeSeconds()));
                    m_Field.Step();
                }
                snapshot.Electric = std::make_shared<FieldSlice>(m_Field.ElectricSlice());
                snapshot.ElectricSeconds = m_Field.TimeSeconds();
                snapshot.ElectricEnergy = m_Field.Energy();
            }
        }
        if (settings.PlasmaEnabled)
        {
            const double target = wallSeconds * settings.PlasmaTimePerSecond;
            const int steps = std::min(static_cast<int>(std::ceil(target / PlasmaTimeStep)), 200);
            for (int step = 0; step < steps; ++step)
            {
                m_Plasma.Step(PlasmaTimeStep);
            }
            m_PlasmaTime += steps * PlasmaTimeStep;
            snapshot.PlasmaTime = m_PlasmaTime;
            snapshot.PlasmaFieldEnergy = m_Plasma.FieldEnergy();
            snapshot.PlasmaKineticEnergy = m_Plasma.KineticEnergy();
            snapshot.PlasmaField.resize(m_Plasma.Cells());
            for (int cell = 0; cell < m_Plasma.Cells(); ++cell)
            {
                snapshot.PlasmaField[cell] = static_cast<float>(m_Plasma.FieldAt(cell));
            }
            snapshot.PhaseCounts.resize(size_t(PhaseResolution) * PhaseResolution);
            const double velocityRange = std::max(0.03, 2.0 * settings.PlasmaPerturbation);
            const auto& positions = m_Plasma.Positions();
            const auto& velocities = m_Plasma.Velocities();
            for (size_t particle = 0; particle < positions.size(); ++particle)
            {
                const int x = static_cast<int>(positions[particle] / m_Plasma.Length() * PhaseResolution);
                const int y = static_cast<int>((0.5 - 0.5 * velocities[particle] / velocityRange) * PhaseResolution);
                if (x >= 0 && x < PhaseResolution && y >= 0 && y < PhaseResolution)
                {
                    ++snapshot.PhaseCounts[size_t(y) * PhaseResolution + x];
                }
            }
        }
        return snapshot;
    }

    AstroBioSimulation::AstroBioSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void AstroBioSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.GravityEnabled && !m_Settings.GrowthEnabled)
        {
            m_QueuedSeconds = 0.0;
            return;
        }
        m_QueuedSeconds += wallSeconds;
        if (m_Job.Pending())
        {
            return;
        }
        const LaboratorySettings settings = m_Settings;
        const double seconds = m_QueuedSeconds;
        const bool reset = m_ResetRequested;
        m_Job.Start([this, settings, seconds, reset] {
            return Solve(settings, seconds, reset);
        });
        m_ResetRequested = false;
        m_QueuedSeconds = 0.0;
    }

    void AstroBioSimulation::PublishCompleted()
    {
        m_Job.Publish(m_Latest);
    }

    void AstroBioSimulation::WaitForIdle()
    {
        m_Job.WaitForIdle();
    }

    AstroBioSimulation::Snapshot AstroBioSimulation::Solve(const LaboratorySettings& settings, double seconds, bool reset)
    {
        if (reset)
        {
            m_Gravity = GravitySystem::InnerSolarSystem();
            m_InitialEnergy = m_Gravity.TotalEnergy();
            m_ElapsedDays = 0.0;
            m_Colony = ColonyGrowth(64, 64, 2.0e-4, 1.0);
            m_Colony.Inoculate(32, 32, 3, 0.05);
            m_ElapsedHours = 0.0;
        }
        Snapshot snapshot;
        if (settings.GravityEnabled)
        {
            const double days = std::min(seconds * settings.GravityDaysPerSecond, 365.0);
            m_Gravity.Advance(days * Day, settings.GravityMaxStepHours * 3600.0);
            m_ElapsedDays += days;
            snapshot.Bodies = m_Gravity.Bodies();
            snapshot.RelativeEnergyChange = m_Gravity.TotalEnergy() / m_InitialEnergy - 1.0;
            snapshot.ElapsedDays = m_ElapsedDays;
        }
        if (settings.GrowthEnabled)
        {
            const double hours = std::min(seconds * settings.GrowthHoursPerSecond, 1.0);
            m_Colony.Advance(hours * 3600.0, settings.Growth);
            m_ElapsedHours += hours;
            snapshot.Biomass = m_Colony.BiomassSlice();
            snapshot.TotalBiomass = m_Colony.TotalBiomass();
            snapshot.TotalSubstrate = m_Colony.TotalSubstrate();
            snapshot.ElapsedHours = m_ElapsedHours;
        }
        return snapshot;
    }
}
