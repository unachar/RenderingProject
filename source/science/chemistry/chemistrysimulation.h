#pragma once

#include "reactiondiffusion.h"
#include "reactionkinetics.h"
#include "science/core/simulationscheduler.h"
#include "science/core/solverjob.h"
#include "science/materials/sciencematerial.h"
#include "science/meteorology/atmospherestate.h"

#include <array>
#include <cstdint>

namespace Science
{
    struct ChemistrySceneSettings
    {
        // 反応拡散（無次元の時間。1 実秒あたり PatternTimePerSecond だけ進める）
        bool ReactionDiffusionEnabled = false;
        int PatternCells = 128;
        float Feed = 0.035f;
        float Kill = 0.060f;
        float PatternFlowX = 0.0f;
        float PatternFlowY = 0.0f;
        float PatternDiffusionU = 0.16f;
        float PatternDiffusionV = 0.08f;
        int PatternSeedHalfSize = 0; // 0 は格子の大きさに合わせる。
        float PatternTimePerSecond = 200.0f;

        // 燃焼（断熱・定圧の均一反応器。物理時間はワールドの時間倍率に従う）
        bool CombustionEnabled = false;
        float EquivalenceRatio = 1.0f;
        float InitialKelvin = 1200.0f;
        float CombustionPressureHectopascals = 1013.25f;
        float CombustionTimeScale = 1.0e-3f; // 燃焼は ms 単位で進むので、さらに遅くして観察する

        // 腐食・酸化（年単位の現象なので、1 実秒あたりの日数で進める）
        bool CorrosionEnabled = false;
        float SulfurDioxideDeposition = 5.0f; // mg/(m²·日)
        float ChlorideDeposition = 3.0f;      // mg/(m²·日)
        float CorrosionDaysPerSecond = 30.0f;
        float FurnaceCelsius = 1000.0f;       // シリコンを置く炉の温度
        float OxidationMinutesPerSecond = 1.0f;

        void Validate();
    };

    // 化学反応：反応拡散のパターンと燃焼反応器（推奨 1–10 Hz）
    class ChemistrySimulation : public SimulationSystem
    {
    public:
        struct Snapshot
        {
            FieldSlice Pattern;
            CombustionReactor Reactor;
            uint64_t Revision = 0;
            double WorkerMilliseconds = 0.0;
        };

        explicit ChemistrySimulation(const ChemistrySceneSettings& settings);

        std::string_view Name() const override
        {
            return "化学反応";
        }
        double UpdateRateHz() const override
        {
            return 10.0;
        }
        double Importance() const override
        {
            return 0.5;
        }
        // 実時間で進める（反応拡散は無次元時間、燃焼は CombustionTimeScale を掛けた物理時間）
        bool UsesWallClock() const override
        {
            return true;
        }
        void Advance(double wallSeconds) override;
        void PublishCompleted();
        void WaitForIdle();

        void RequestReset()
        {
            m_ResetPattern = true;
            m_ResetCombustion = true;
        }
        void RequestPatternReset()
        {
            m_ResetPattern = true;
        }
        void RequestCombustionReset()
        {
            m_ResetCombustion = true;
        }
        const FieldSlice& PatternSlice() const
        {
            return m_Latest.Pattern;
        }
        uint64_t Revision() const
        {
            return m_Latest.Revision;
        }
        double WorkerCostMilliseconds() const override
        {
            return m_Settings.ReactionDiffusionEnabled || m_Settings.CombustionEnabled ? m_Latest.WorkerMilliseconds : 0.0;
        }
        const CombustionReactor& Reactor() const
        {
            return m_Latest.Reactor;
        }

    private:
        Snapshot Solve(const ChemistrySceneSettings& settings, double seconds, bool resetPattern, bool resetCombustion);

        const ChemistrySceneSettings& m_Settings;
        Snapshot m_Latest;
        double m_QueuedSeconds = 0.0;
        bool m_ResetPattern = true;
        bool m_ResetCombustion = true;

        ReactionDiffusion m_Pattern;
        CombustionReactor m_Reactor;
        int m_BuiltCells = 0;
        int m_BuiltSeedHalfSize = -1;
        float m_BuiltEquivalence = 0.0f;
        float m_BuiltInitialKelvin = 0.0f;
        float m_BuiltPressure = 0.0f;
        SolverJob<Snapshot> m_Job;
    };

    // 腐食と酸化：大気にさらした炭素鋼と、炉の中のシリコン（推奨 0.1–1 Hz）
    class CorrosionSimulation : public SimulationSystem
    {
    public:
        CorrosionSimulation(const ChemistrySceneSettings& settings, const AtmosphereSettings& atmosphere);

        std::string_view Name() const override
        {
            return "腐食と酸化";
        }
        double UpdateRateHz() const override
        {
            return 1.0;
        }
        double Importance() const override
        {
            return 0.3;
        }
        // 実時間で進める（ワールドの時間倍率ではなく、設定の日数・分数の倍率を使う）
        bool UsesWallClock() const override
        {
            return true;
        }
        void Advance(double wallSeconds) override;

        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const ScienceMaterial& Steel() const
        {
            return m_Steel;
        }
        const ScienceMaterial& Silicon() const
        {
            return m_Silicon;
        }
        CorrosionEnvironment Environment() const;
        double ExposedDays() const
        {
            return m_ExposedDays;
        }
        double FurnaceMinutes() const
        {
            return m_FurnaceMinutes;
        }
        // 鋼・シリコンの状態が変わるたびに増える。表示側は同じ値の間は描き直さない。
        uint64_t Revision() const
        {
            return m_Revision;
        }

    private:
        const ChemistrySceneSettings& m_Settings;
        const AtmosphereSettings& m_Atmosphere;
        uint64_t m_Revision = 0;
        ScienceMaterial m_Steel{ScienceMaterialKind::CarbonSteel};
        ScienceMaterial m_Silicon{ScienceMaterialKind::Silicon};
        double m_ExposedDays = 0.0;
        double m_FurnaceMinutes = 0.0;
        bool m_ResetRequested = true;
    };
}
