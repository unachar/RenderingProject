#pragma once

#include "simulationgraph.h"
#include "science/gpu/simulationlod.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace Science
{
    // 現象ごとに更新頻度の異なるソルバー（Multi-rate Simulation）。
    class SimulationSystem
    {
    public:
        virtual ~SimulationSystem() = default;
        virtual std::string_view Name() const = 0;
        // 依存するシステム名。依存先が同じフレームで先に更新される。
        virtual std::vector<std::string> Dependencies() const
        {
            return {};
        }
        // 実時間での更新頻度 [Hz]。
        virtual double UpdateRateHz() const = 0;
        // simulatedSeconds だけ物理時間を進める。刻み幅の分割はシステム側の安定条件で決める。
        virtual void Advance(double simulatedSeconds) = 0;
        virtual double WorkerCostMilliseconds() const
        {
            return 0.0;
        }
        // 負荷が予算を超えたとき、重要度の低い系から更新頻度を下げる（Simulation LOD）。
        virtual double Importance() const
        {
            return 1.0;
        }
        // true なら Advance に実時間（時間倍率を掛けない秒数）を渡す。年単位の現象など、独自の倍率で進める系に使う。
        virtual bool UsesWallClock() const
        {
            return false;
        }
    };

    // 実時間の経過を物理時間（時間倍率を掛けた値）へ変換し、各システムをその更新頻度で呼ぶ。
    // 描画フレームとは独立し、表示側は各システムが公開する読み取り専用の状態を使う。
    class SimulationScheduler
    {
    public:
        struct SystemStatus
        {
            std::string Name;
            double TargetRateHz = 0.0;
            double MeasuredRateHz = 0.0;
            double LastCostMilliseconds = 0.0;
            double RateScale = 1.0; // Simulation LOD による更新頻度の倍率
            double WorkerMilliseconds = 0.0;
        };

        void Register(std::shared_ptr<SimulationSystem> system);
        using TimingSink = void (*)(std::string_view, double);
        void Update(double wallSeconds, TimingSink timing = nullptr);

        void SetTimeScale(double scale);
        double TimeScale() const
        {
            return m_TimeScale;
        }
        void SetPaused(bool paused)
        {
            m_Paused = paused;
        }
        bool IsPaused() const
        {
            return m_Paused;
        }
        double SimulatedSeconds() const
        {
            return m_SimulatedSeconds;
        }
        void ResetClock()
        {
            m_SimulatedSeconds = 0.0;
        }
        const std::string& GraphError() const
        {
            return m_GraphError;
        }
        std::vector<SystemStatus> Status() const;
        // 計算負荷の予算 [ms/実時間 1 s]。0 なら制限しない。
        void SetBudget(double millisecondsPerSecond)
        {
            m_BudgetMillisecondsPerSecond = std::isfinite(millisecondsPerSecond) ? std::max(millisecondsPerSecond, 0.0) : 0.0;
        }
        double Budget() const
        {
            return m_BudgetMillisecondsPerSecond;
        }

    private:
        struct Entry
        {
            std::shared_ptr<SimulationSystem> System;
            double PendingWallSeconds = 0.0;
            double MeasuredRateHz = 0.0;
            double LastCostMilliseconds = 0.0;
            double AverageCostMilliseconds = 0.0; // 指数移動平均（LOD の判断に使う）
            double RateScale = 1.0;
        };
        void UpdateLod();

        void RebuildOrder();

        std::vector<Entry> m_Entries;
        std::vector<SimulationLod::Load> m_Loads;
        double m_PreviousBudget = -1.0;
        std::vector<size_t> m_Order;
        std::string m_GraphError;
        double m_TimeScale = 1.0;
        double m_SimulatedSeconds = 0.0;
        bool m_Paused = false;
        double m_BudgetMillisecondsPerSecond = 50.0;
    };
}
