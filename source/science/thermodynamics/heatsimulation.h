#pragma once

#include "heatsolver.h"
#include "science/core/simulationscheduler.h"
#include "science/core/solverjob.h"
#include "science/meteorology/atmospherestate.h"

namespace Science
{
    // 熱と相変化の実験場：板（Slab）の上に塊（Block）を置き、板の下面の中央を加熱する。
    // 周囲の気温・湿度はワールド共通の大気（地表の値）を使う。
    struct HeatSceneSettings
    {
        bool Enabled = false;
        int CellsPerSide = 24;           // 立方体の計算領域の 1 辺のセル数
        float CellMeters = 0.02f;
        MaterialId SlabMaterial = MaterialId::Granite;
        MaterialId BlockMaterial = MaterialId::Water;
        float BlockCelsius = -10.0f;
        float HeaterWatts = 150.0f;
        float ConvectionCoefficient = 10.0f; // W/(m²·K)
        float SolarIrradiance = 0.0f;        // W/m²
        bool Radiation = true;
        bool Evaporation = true;
        float TimeScale = 1.0f;              // ワールドの時間倍率にさらに掛ける倍率

        void Validate();
    };

    class HeatSimulation : public SimulationSystem
    {
    public:
        struct Snapshot
        {
            FieldSlice Temperature;
            FieldSlice Liquid;
            FieldSlice WaterAmount;
            FieldSlice Condensation;
            double Energy = 0.0;
            double Water = 0.0;
            double DroppedSeconds = 0.0;
            uint64_t Revision = 0;
            double WorkerMilliseconds = 0.0;
        };

        HeatSimulation(const HeatSceneSettings& settings, const AtmosphereSettings& atmosphere);

        std::string_view Name() const override
        {
            return "熱伝導と相変化";
        }
        // 熱伝導の推奨は 5–10 Hz
        double UpdateRateHz() const override
        {
            return 5.0;
        }
        void Advance(double simulatedSeconds) override;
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
            return m_Settings.Enabled ? m_Latest.WorkerMilliseconds : 0.0;
        }

    private:
        void Build(const HeatSceneSettings& settings, double ambientKelvin);
        Snapshot Solve(const HeatSceneSettings& settings, const HeatEnvironment& environment,
                       double seconds, bool reset);

        const HeatSceneSettings& m_Settings;
        const AtmosphereSettings& m_Atmosphere;
        Snapshot m_Latest;
        double m_QueuedSeconds = 0.0;
        bool m_ResetRequested = true;

        // Owned by the in-flight job. The main thread consumes only its published slice and diagnostics.
        HeatSceneSettings m_Built{};
        HeatGrid m_Grid;
        double m_DroppedSeconds = 0.0;
        SolverJob<Snapshot> m_Job;
    };
}
