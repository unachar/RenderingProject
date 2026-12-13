#include "simulationscheduler.h"

#include "science/gpu/simulationlod.h"

#include <algorithm>
#include <chrono>
#include <cmath>

namespace Science
{
    namespace
    {
        // 編集操作やデバッガでの停止の後に、溜まった時間を一度に進めないための上限。
        constexpr double MaxWallStepSeconds = 0.25;
    }

    void SimulationScheduler::Register(std::shared_ptr<SimulationSystem> system)
    {
        if (!system)
        {
            return;
        }
        m_Entries.push_back({std::move(system)});
        RebuildOrder();
    }

    void SimulationScheduler::RebuildOrder()
    {
        SimulationGraph graph;
        for (const Entry& entry : m_Entries)
        {
            graph.AddNode(entry.System->Name(), entry.System->Dependencies());
        }
        m_GraphError.clear();
        m_Order = graph.ResolveOrder(&m_GraphError);
        if (m_Order.empty() && !m_Entries.empty())
        {
            // 依存関係が解決できなくても、登録順で更新は続ける（エラーは UI に表示する）。
            for (size_t index = 0; index < m_Entries.size(); ++index)
            {
                m_Order.push_back(index);
            }
        }
    }

    void SimulationScheduler::SetTimeScale(double scale)
    {
        m_TimeScale = std::isfinite(scale) ? std::clamp(scale, 0.0, 10000.0) : 1.0;
    }

    void SimulationScheduler::Update(double wallSeconds, TimingSink timing)
    {
        if (m_Paused || !std::isfinite(wallSeconds) || wallSeconds <= 0.0)
        {
            return;
        }
        const double wall = std::min(wallSeconds, MaxWallStepSeconds);
        m_SimulatedSeconds += wall * m_TimeScale;
        UpdateLod();
        for (size_t index : m_Order)
        {
            Entry& entry = m_Entries[index];
            entry.PendingWallSeconds += wall;
            const double rate = entry.System->UpdateRateHz() * entry.RateScale;
            if (rate <= 0.0 || entry.PendingWallSeconds < 1.0 / rate)
            {
                continue;
            }
            const auto start = std::chrono::steady_clock::now();
            const double timeScale = entry.System->UsesWallClock() ? 1.0 : m_TimeScale;
            entry.System->Advance(entry.PendingWallSeconds * timeScale);
            const auto end = std::chrono::steady_clock::now();
            entry.LastCostMilliseconds = std::chrono::duration<double, std::milli>(end - start).count();
            if (timing)
            {
                timing(entry.System->Name(), entry.LastCostMilliseconds);
            }
            const double computeCost = entry.LastCostMilliseconds + entry.System->WorkerCostMilliseconds();
            entry.AverageCostMilliseconds += 0.2 * (computeCost - entry.AverageCostMilliseconds);
            entry.MeasuredRateHz = 1.0 / entry.PendingWallSeconds;
            entry.PendingWallSeconds = 0.0;
        }
    }

    void SimulationScheduler::UpdateLod()
    {
        bool changed = m_PreviousBudget != m_BudgetMillisecondsPerSecond || m_Loads.size() != m_Entries.size();
        m_Loads.resize(m_Entries.size());
        for (size_t i = 0; i < m_Entries.size(); ++i)
        {
            const auto& entry = m_Entries[i];
            const SimulationLod::Load load{entry.System->UpdateRateHz(), entry.AverageCostMilliseconds,
                                           entry.System->Importance()};
            auto& previous = m_Loads[i];
            changed |= previous.TargetRateHz != load.TargetRateHz || previous.CostMilliseconds != load.CostMilliseconds ||
                       previous.Importance != load.Importance;
            previous = load;
        }
        if (!changed)
        {
            return;
        }
        const auto scales = SimulationLod::RateScales(m_Loads, m_BudgetMillisecondsPerSecond);
        m_PreviousBudget = m_BudgetMillisecondsPerSecond;
        for (size_t index = 0; index < m_Entries.size(); ++index)
        {
            m_Entries[index].RateScale = scales[index];
        }
    }

    std::vector<SimulationScheduler::SystemStatus> SimulationScheduler::Status() const
    {
        std::vector<SystemStatus> status;
        for (size_t index : m_Order)
        {
            const Entry& entry = m_Entries[index];
            status.push_back({std::string(entry.System->Name()), entry.System->UpdateRateHz(), entry.MeasuredRateHz,
                              entry.LastCostMilliseconds, entry.RateScale, entry.System->WorkerCostMilliseconds()});
        }
        return status;
    }
}
