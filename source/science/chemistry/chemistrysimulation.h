#pragma once

#include "reactiondiffusion.h"
#include "reactionkinetics.h"
#include "science/core/simulationscheduler.h"
#include "science/materials/sciencematerial.h"
#include "science/meteorology/atmospherestate.h"

#include <array>

namespace Science
{
    struct ChemistrySceneSettings
    {
        // 反応拡散（無次元の時間。1 実秒あたり PatternTimePerSecond だけ進める）
        bool ReactionDiffusionEnabled = false;
        int PatternCells = 128;
        float Feed = 0.035f;
        float Kill = 0.060f;
        float PatternTimePerSecond = 200.0f;

        // 燃焼（断熱・定圧の均一反応器。物理時間はワールドの時間倍率に従う）
        bool CombustionEnabled = false;
        float EquivalenceRatio = 1.0f;
        float InitialKelvin = 1200.0f;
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

        void RequestReset()
        {
            m_ResetRequested = true;
        }
        const ReactionDiffusion& Pattern() const
        {
            return m_Pattern;
        }
        const CombustionReactor& Reactor() const
        {
            return m_Reactor;
        }

    private:
        void Reset();

        const ChemistrySceneSettings& m_Settings;
        ReactionDiffusion m_Pattern;
        CombustionReactor m_Reactor;
        int m_BuiltCells = 0;
        float m_BuiltEquivalence = 0.0f;
        float m_BuiltInitialKelvin = 0.0f;
        bool m_ResetRequested = true;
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

    private:
        const ChemistrySceneSettings& m_Settings;
        const AtmosphereSettings& m_Atmosphere;
        ScienceMaterial m_Steel{ScienceMaterialKind::CarbonSteel};
        ScienceMaterial m_Silicon{ScienceMaterialKind::Silicon};
        double m_ExposedDays = 0.0;
        double m_FurnaceMinutes = 0.0;
        bool m_ResetRequested = true;
    };
}
