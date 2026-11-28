#pragma once

#include "science/core/validationreport.h"

#include <vector>

namespace Science
{
    // Simulation LOD：計算の負荷（更新頻度 × 1 回のコスト）が予算を超えたとき、重要度の低い系から更新頻度を下げる。
    // 下げた系は 1 回に進める物理時間が長くなるだけで、物理時間そのものは失わない（スケジューラーが溜めて渡す）。
    class SimulationLod
    {
    public:
        struct Load
        {
            double TargetRateHz = 0.0;
            double CostMilliseconds = 0.0; // 1 回の更新のコスト（平滑化した値）
            double Importance = 1.0;       // 大きいほど後まで頻度を保つ
        };

        static constexpr double MinimumScale = 0.1;

        // 各系の更新頻度に掛ける倍率（0.1〜1）。予算 [ms/実時間 1 s] が 0 以下なら制限しない。
        static std::vector<double> RateScales(const std::vector<Load>& loads, double budgetMillisecondsPerSecond);
    };

    ValidationReport RunSimulationLodValidation();
}
