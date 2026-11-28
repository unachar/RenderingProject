#pragma once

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

        bool ElectromagneticEnabled = false;
        int FieldStepsPerSecond = 300;
        float SourceFrequencyGigahertz = 10.0f; // 1 mm の格子で波長 30 セル

        bool PlasmaEnabled = false;
        float PlasmaTimePerSecond = 5.0f; // 規格化時間 ω_p t
        float PlasmaPerturbation = 0.01f;

        bool GravityEnabled = false;
        float GravityDaysPerSecond = 10.0f;

        bool GrowthEnabled = false;
        float GrowthHoursPerSecond = 0.5f;

        void Validate();
    };

    // 地形侵食：熱侵食と水による侵食を交互に進める（推奨 10–30 Hz）
    class ErosionSimulation : public SimulationSystem
    {
    public:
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
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const TerrainErosion& Terrain() const
        {
            return m_Terrain;
        }
        double InitialVolume() const
        {
            return m_InitialVolume;
        }
        long long Steps() const
        {
            return m_Steps;
        }

    private:
        const LaboratorySettings& m_Settings;
        TerrainErosion m_Terrain;
        double m_InitialVolume = 0.0;
        double m_PendingSteps = 0.0;
        long long m_Steps = 0;
        bool m_ResetRequested = true;
    };

    // 電磁場（FDTD）と静電プラズマ（PIC）
    class FieldSimulation : public SimulationSystem
    {
    public:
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
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const ElectromagneticField& Field() const
        {
            return m_Field;
        }
        const ElectrostaticPlasma& Plasma() const
        {
            return m_Plasma;
        }
        double PlasmaTime() const
        {
            return m_PlasmaTime;
        }

    private:
        const LaboratorySettings& m_Settings;
        ElectromagneticField m_Field;
        ElectrostaticPlasma m_Plasma;
        double m_PlasmaTime = 0.0;
        double m_PendingFieldSteps = 0.0;
        bool m_ResetRequested = true;
    };

    // 天体（N 体重力）とコロニーの成長
    class AstroBioSimulation : public SimulationSystem
    {
    public:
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
        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const GravitySystem& Gravity() const
        {
            return m_Gravity;
        }
        double InitialEnergy() const
        {
            return m_InitialEnergy;
        }
        double ElapsedDays() const
        {
            return m_ElapsedDays;
        }
        const ColonyGrowth& Colony() const
        {
            return m_Colony;
        }
        double ElapsedHours() const
        {
            return m_ElapsedHours;
        }

    private:
        const LaboratorySettings& m_Settings;
        GravitySystem m_Gravity;
        ColonyGrowth m_Colony;
        double m_InitialEnergy = 0.0;
        double m_ElapsedDays = 0.0;
        double m_ElapsedHours = 0.0;
        bool m_ResetRequested = true;
    };
}
