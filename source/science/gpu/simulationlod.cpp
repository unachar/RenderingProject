#include "simulationlod.h"

#include "sparsefield.h"

#include <algorithm>
#include <numeric>
#include <random>

namespace Science
{
    std::vector<double> SimulationLod::RateScales(const std::vector<Load>& loads, double budgetMillisecondsPerSecond)
    {
        std::vector<double> scales(loads.size(), 1.0);
        if (budgetMillisecondsPerSecond <= 0.0)
        {
            return scales;
        }
        double total = 0.0;
        for (const Load& load : loads)
        {
            total += load.TargetRateHz * load.CostMilliseconds;
        }
        double excess = total - budgetMillisecondsPerSecond;
        if (excess <= 0.0)
        {
            return scales;
        }
        std::vector<size_t> order(loads.size());
        std::iota(order.begin(), order.end(), 0);
        std::stable_sort(order.begin(), order.end(),
                         [&](size_t a, size_t b) { return loads[a].Importance < loads[b].Importance; });
        for (size_t index : order)
        {
            const double load = loads[index].TargetRateHz * loads[index].CostMilliseconds;
            if (load <= 0.0)
            {
                continue;
            }
            // この系だけで削れる量の上限は load × (1 − 最小倍率)
            const double saving = std::min(excess, load * (1.0 - MinimumScale));
            scales[index] = 1.0 - saving / load;
            excess -= saving;
            if (excess <= 0.0)
            {
                break;
            }
        }
        return scales;
    }

    ValidationReport RunSimulationLodValidation()
    {
        ValidationReport report;
        // 重要度 3, 1, 2 の系。負荷 10 + 30 + 20 = 60 ms/s を予算 40 ms/s に収める。
        const std::vector<SimulationLod::Load> loads = {{10.0, 1.0, 3.0}, {10.0, 3.0, 1.0}, {10.0, 2.0, 2.0}};
        const std::vector<double> scales = SimulationLod::RateScales(loads, 40.0);
        double total = 0.0;
        for (size_t index = 0; index < loads.size(); ++index)
        {
            total += loads[index].TargetRateHz * scales[index] * loads[index].CostMilliseconds;
        }
        report.push_back({"LOD 調整後の負荷", total, 40.0, 1.0e-9, "ms/s", "予算どおり"});
        report.push_back({"LOD 最重要の系の倍率", scales[0], 1.0, 0.0, "", "重要度の低い系から下げる"});

        // Sparse Grid：まばらな書き込みを密な配列と比べ、値の一致とメモリの削減を確かめる。
        SparseField sparse(256, 128, 256, 0.0f);
        std::vector<float> dense(static_cast<size_t>(256) * 128 * 256, 0.0f);
        std::mt19937 random(7);
        std::uniform_int_distribution<int> coordinate(0, 1 << 30);
        for (int sample = 0; sample < 20000; ++sample)
        {
            // 雲のように一部の領域（中央の塊）にだけ値がある場
            const int x = 96 + coordinate(random) % 64;
            const int y = 32 + coordinate(random) % 32;
            const int z = 96 + coordinate(random) % 64;
            const float value = static_cast<float>(sample % 101) * 0.01f + 0.01f;
            sparse.Set(x, y, z, value);
            dense[(static_cast<size_t>(z) * 128 + y) * 256 + x] = value;
        }
        double maximumError = 0.0;
        for (int z = 0; z < 256; z += 3)
        {
            for (int y = 0; y < 128; y += 3)
            {
                for (int x = 0; x < 256; x += 3)
                {
                    maximumError = std::max(maximumError, double(std::abs(sparse.Get(x, y, z) -
                                                                         dense[(static_cast<size_t>(z) * 128 + y) * 256 + x])));
                }
            }
        }
        report.push_back({"Sparse Grid 密な配列との差", maximumError, 0.0, 0.0, "", "同じ書き込み"});
        const double ratio = static_cast<double>(sparse.MemoryBytes()) / (dense.size() * sizeof(float));
        report.push_back({"Sparse Grid メモリ比（密 = 1）", ratio, 0.0, 0.1, "", "確保したブリックだけ持つ"});
        return report;
    }
}
