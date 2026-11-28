#include "laboratory.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double Day = 86400.0;
        constexpr double FieldCellMeters = 1.0e-3;
        constexpr int FieldCells = 160;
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
        FieldStepsPerSecond = std::clamp(FieldStepsPerSecond, 0, 6000);
        SourceFrequencyGigahertz = Bounded(SourceFrequencyGigahertz, 10.0f, 1.0f, 60.0f);
        PlasmaTimePerSecond = Bounded(PlasmaTimePerSecond, 5.0f, 0.0f, 100.0f);
        PlasmaPerturbation = Bounded(PlasmaPerturbation, 0.01f, 0.0f, 0.2f);
        GravityDaysPerSecond = Bounded(GravityDaysPerSecond, 10.0f, 0.0f, 3650.0f);
        GrowthHoursPerSecond = Bounded(GrowthHoursPerSecond, 0.5f, 0.0f, 24.0f);
    }

    ErosionSimulation::ErosionSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void ErosionSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.ErosionEnabled)
        {
            return;
        }
        if (m_ResetRequested || m_Terrain.Width() != m_Settings.ErosionCells)
        {
            const int size = m_Settings.ErosionCells;
            m_Terrain = TerrainErosion(size, size, 1.0);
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
            m_ResetRequested = false;
        }
        ErosionSettings erosion;
        erosion.TalusAngleDegrees = m_Settings.TalusAngleDegrees;
        erosion.RainMetersPerStep = m_Settings.RainMillimetersPerStep * 1.0e-3;
        erosion.SedimentCapacity = m_Settings.SedimentCapacity;
        m_PendingSteps += wallSeconds * m_Settings.ErosionStepsPerSecond;
        const int steps = std::min(static_cast<int>(m_PendingSteps), MaxErosionStepsPerUpdate);
        m_PendingSteps = std::min(m_PendingSteps - steps, 1.0); // 追いつけない分は捨てる
        for (int step = 0; step < steps; ++step)
        {
            m_Terrain.HydraulicStep(erosion);
            m_Terrain.ThermalStep(erosion);
            ++m_Steps;
        }
    }

    FieldSimulation::FieldSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void FieldSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.ElectromagneticEnabled && !m_Settings.PlasmaEnabled)
        {
            return;
        }
        if (m_ResetRequested)
        {
            m_Field = ElectromagneticField(FieldCells, FieldCells, FieldCellMeters);
            m_Plasma = ElectrostaticPlasma(64, 20000, 2.0 * Units::Pi);
            m_Plasma.Perturb(m_Settings.PlasmaPerturbation, 1);
            m_PlasmaTime = 0.0;
            m_PendingFieldSteps = 0.0;
            m_ResetRequested = false;
        }
        if (m_Settings.ElectromagneticEnabled)
        {
            m_PendingFieldSteps += wallSeconds * m_Settings.FieldStepsPerSecond;
            const int steps = std::min(static_cast<int>(m_PendingFieldSteps), MaxFieldStepsPerUpdate);
            m_PendingFieldSteps = std::min(m_PendingFieldSteps - steps, 1.0);
            const double omega = 2.0 * Units::Pi * m_Settings.SourceFrequencyGigahertz * 1.0e9;
            for (int step = 0; step < steps; ++step)
            {
                // 中央の点に正弦波の電流源（小さな振幅を毎刻み足す）
                m_Field.AddSoftSource(FieldCells / 3, FieldCells / 2, std::sin(omega * m_Field.TimeSeconds()));
                m_Field.Step();
            }
        }
        if (m_Settings.PlasmaEnabled)
        {
            const double target = wallSeconds * m_Settings.PlasmaTimePerSecond;
            const int steps = std::min(static_cast<int>(std::ceil(target / PlasmaTimeStep)), 200);
            for (int step = 0; step < steps; ++step)
            {
                m_Plasma.Step(PlasmaTimeStep);
            }
            m_PlasmaTime += steps * PlasmaTimeStep;
        }
    }

    AstroBioSimulation::AstroBioSimulation(const LaboratorySettings& settings) : m_Settings(settings)
    {
    }

    void AstroBioSimulation::Advance(double wallSeconds)
    {
        if (!m_Settings.GravityEnabled && !m_Settings.GrowthEnabled)
        {
            return;
        }
        if (m_ResetRequested)
        {
            m_Gravity = GravitySystem::InnerSolarSystem();
            m_InitialEnergy = m_Gravity.TotalEnergy();
            m_ElapsedDays = 0.0;
            m_Colony = ColonyGrowth(64, 64, 2.0e-4, 1.0);
            m_Colony.Inoculate(32, 32, 3, 0.05);
            m_ElapsedHours = 0.0;
            m_ResetRequested = false;
        }
        if (m_Settings.GravityEnabled)
        {
            const double days = std::min(wallSeconds * m_Settings.GravityDaysPerSecond, 365.0);
            m_Gravity.Advance(days * Day, 0.25 * Day);
            m_ElapsedDays += days;
        }
        if (m_Settings.GrowthEnabled)
        {
            const double hours = std::min(wallSeconds * m_Settings.GrowthHoursPerSecond, 1.0);
            m_Colony.Advance(hours * 3600.0, GrowthParameters{});
            m_ElapsedHours += hours;
        }
    }
}
