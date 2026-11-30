#pragma once

#include <cstdint>
#include "solverjob.h"

#include "science/biology/growth.h"
#include "science/core/simulationscheduler.h"
#include "science/geology/erosion.h"
#include "science/physics/electromagnetics.h"
#include "science/physics/gravity.h"

namespace Science
{
    // Phase 5–6 の実験場の設定。どの現象も固有の時間尺度が実時間と大きく違うので、
    // ワールドの時間倍率ではなく「実時間 1 秒あたりにどれだけ進めるか」で指定する。
    struct LaboratorySettings
    {
        bool ErosionEnabled = false;
        int ErosionCells = 128;
        float ErosionStepsPerSecond = 20.0f;
        float TalusAngleDegrees = 33.0f;
        float RainMillimetersPerStep = 2.0f;
        float SedimentCapacity = 0.05f;
        float ErosionCellMeters = 1.0f;
        float ThermalErosionRate = 0.5f;
        float ErosionEvaporationFraction = 0.02f;
        float ErosionFraction = 0.3f;
        float DepositionFraction = 0.3f;

        bool ElectromagneticEnabled = false;
        int FieldStepsPerSecond = 300;
        float SourceFrequencyGigahertz = 10.0f; // 1 mm の格子で波長 30 セル
        float FieldCellMillimeters = 1.0f;

        bool PlasmaEnabled = false;
        float PlasmaTimePerSecond = 5.0f; // 規格化時間 ω_p t
        float PlasmaPerturbation = 0.01f;
        int PlasmaCells = 64;
        int PlasmaParticles = 20000;
        int PlasmaMode = 1;

        bool GravityEnabled = false;
        float GravityDaysPerSecond = 10.0f;
        float GravityMaxStepHours = 6.0f;

        bool GrowthEnabled = false;
        float GrowthHoursPerSecond = 0.5f;
        GrowthParameters Growth;

        void Validate();
    };

    // 地形侵食：熱侵食と水による侵食を交互に進める（推奨 10–30 Hz）
    class ErosionSimulation : public SimulationSystem
    {
    public:
        struct Snapshot
        {
            FieldSlice Height;
            FieldSlice Water;
            double RelativeVolumeChange = 0.0;
            double MaxSlopeDegrees = 0.0;
            long long Steps = 0;
            uint64_t Revision = 0;
            double WorkerMilliseconds = 0.0;
        };

        explicit ErosionSimulation(const LaboratorySettings& settings);
        std::string_view Name() const override
        {
            return "地形侵食";
        }
        double UpdateRateHz() const override
        {
            return 10.0;
        }
        double Importance() const override
        {
            return 0.3;
        }
        bool UsesWallClock() const override
        {
            return true;
        }
        void Advance(double wallSeconds) override;
        void PublishCompleted();
        void WaitForIdle();
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const Snapshot& Latest() const
        {
            return m_Latest;
        }
        double WorkerCostMilliseconds() const override
        {
            return m_Settings.ErosionEnabled ? m_Latest.WorkerMilliseconds : 0.0;
        }

    private:
        Snapshot Solve(const LaboratorySettings& settings, double seconds, bool reset);
        const LaboratorySettings& m_Settings;
        Snapshot m_Latest;
        double m_QueuedSeconds = 0.0;
        bool m_ResetRequested = true;

        TerrainErosion m_Terrain;
        float m_TerrainCellMeters = 0.0f;
        double m_InitialVolume = 0.0;
        double m_PendingSteps = 0.0;
        long long m_Steps = 0;
        SolverJob<Snapshot> m_Job;
    };

    // 電磁場（FDTD）と静電プラズマ（PIC）
    class FieldSimulation : public SimulationSystem
    {
    public:
        static constexpr int PhaseResolution = 128;
        struct Snapshot
        {
            std::shared_ptr<const FieldSlice> Electric;
            std::vector<float> PlasmaField;
            std::vector<uint16_t> PhaseCounts;
            double ElectricSeconds = 0.0;
            double ElectricEnergy = 0.0;
            bool ElectricOnGpu = false;
            double PlasmaTime = 0.0;
            double PlasmaFieldEnergy = 0.0;
            double PlasmaKineticEnergy = 0.0;
            uint64_t Revision = 0;
            double WorkerMilliseconds = 0.0;
        };

        explicit FieldSimulation(const LaboratorySettings& settings);
        std::string_view Name() const override
        {
            return "電磁場とプラズマ";
        }
        double UpdateRateHz() const override
        {
            return 30.0;
        }
        double Importance() const override
        {
            return 0.3;
        }
        bool UsesWallClock() const override
        {
            return true;
        }
        void Advance(double wallSeconds) override;
        void PublishCompleted();
        void WaitForIdle();
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const Snapshot& Latest() const
        {
            return m_Latest;
        }
        double WorkerCostMilliseconds() const override
        {
            return m_Settings.ElectromagneticEnabled || m_Settings.PlasmaEnabled ? m_Latest.WorkerMilliseconds : 0.0;
        }

    private:
        Snapshot Solve(const LaboratorySettings& settings, double wallSeconds, bool reset);

        const LaboratorySettings& m_Settings;
        Snapshot m_Latest;
        double m_QueuedWallSeconds = 0.0;
        bool m_ResetRequested = true;

        ElectromagneticField m_Field;
        ElectrostaticPlasma m_Plasma;
        double m_PlasmaTime = 0.0;
        double m_PendingFieldSteps = 0.0;
        bool m_TryGpuElectric = true;
        bool m_ElectricNeedsReset = true;
        float m_FieldCellMillimeters = 0.0f;
        float m_PlasmaPerturbation = 0.0f;
        int m_PlasmaCells = 0;
        int m_PlasmaParticles = 0;
        int m_PlasmaMode = 0;
        SolverJob<Snapshot> m_Job;
    };

    // 天体（N 体重力）とコロニーの成長
    class AstroBioSimulation : public SimulationSystem
    {
    public:
        struct Snapshot
        {
            std::vector<Body> Bodies;
            FieldSlice Biomass;
            double RelativeEnergyChange = 0.0;
            double ElapsedDays = 0.0;
            double ElapsedHours = 0.0;
            double TotalBiomass = 0.0;
            double TotalSubstrate = 0.0;
            uint64_t Revision = 0;
            double WorkerMilliseconds = 0.0;
        };

        explicit AstroBioSimulation(const LaboratorySettings& settings);
        std::string_view Name() const override
        {
            return "天体と生物の成長";
        }
        double UpdateRateHz() const override
        {
            return 10.0;
        }
        double Importance() const override
        {
            return 0.3;
        }
        bool UsesWallClock() const override
        {
            return true;
        }
        void Advance(double wallSeconds) override;
        void PublishCompleted();
        void WaitForIdle();
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const Snapshot& Latest() const
        {
            return m_Latest;
        }
        double WorkerCostMilliseconds() const override
        {
            return m_Settings.GravityEnabled || m_Settings.GrowthEnabled ? m_Latest.WorkerMilliseconds : 0.0;
        }

    private:
        Snapshot Solve(const LaboratorySettings& settings, double seconds, bool reset);
        const LaboratorySettings& m_Settings;
        Snapshot m_Latest;
        double m_QueuedSeconds = 0.0;
        bool m_ResetRequested = true;

        GravitySystem m_Gravity;
        ColonyGrowth m_Colony;
        double m_InitialEnergy = 0.0;
        double m_ElapsedDays = 0.0;
        double m_ElapsedHours = 0.0;
        SolverJob<Snapshot> m_Job;
    };
}
