#pragma once

#include "laboratory.h"
#include "science/chemistry/chemistrysimulation.h"
#include "science/meteorology/atmospherestate.h"
#include "science/meteorology/cloudsimulation.h"
#include "science/thermodynamics/heatsimulation.h"
#include "simulationscheduler.h"

#include <memory>

namespace Science
{
    // 時間の進め方。描画フレームとは独立した物理時間の設定。
    struct ScienceTimeSettings
    {
        float TimeScale = 30.0f; // 実時間 1 秒あたりに進める物理時間 [s]
        bool Paused = false;
        // 計算負荷の予算 [ms/実時間 1 s]。超えると重要度の低い系から更新頻度を下げる。0 で無制限。
        float BudgetMillisecondsPerSecond = 50.0f;

        void Validate();
    };

    // ワールドで共有する科学の状態（大気など）と、全ソルバーのスケジューラーを持つ。
    // 設定値は主スレッドで編集し、各ソルバーは更新の開始時に値をコピーして使う。
    struct SceneSimulationSettings
    {
        ScienceTimeSettings Time;
        AtmosphereSettings Atmosphere;
        CloudModelSettings Clouds;
        HeatSceneSettings Heat;
        ChemistrySceneSettings Chemistry;
        LaboratorySettings Laboratory;
    };

    class ScienceEngine
    {
    public:
        static void Update(double wallSeconds, SimulationScheduler::TimingSink timing = nullptr,
                           const SceneSimulationSettings* scene = nullptr);
        static void Shutdown();
        static SceneSimulationSettings& ProjectSettings();
        static bool HasSceneSettings();

        static AtmosphereSettings& Atmosphere();
        static CloudModelSettings& CloudModel();
        static ScienceTimeSettings& Time();
        static SimulationScheduler& Scheduler();
        static CloudSimulation& Clouds();

        // Phase 2：熱伝導と相変化の実験場
        static HeatSceneSettings& HeatScene();
        static HeatSimulation& Heat();
        // Phase 4：化学反応・腐食・酸化
        static ChemistrySceneSettings& ChemistryScene();
        static ChemistrySimulation& Chemistry();
        static CorrosionSimulation& Corrosion();
        // Phase 5–6：地形侵食・電磁場・プラズマ・天体・生物の成長
        static LaboratorySettings& Laboratory();
        static ErosionSimulation& Erosion();
        static FieldSimulation& Fields();
        static AstroBioSimulation& AstroBio();

        // 大気の設定から求めた鉛直プロファイルと空気塊の診断。設定が変わったときだけ再計算する。
        static const AtmosphereProfile& Profile();
        static const ParcelAnalysis& SurfaceParcel();
    };
}
