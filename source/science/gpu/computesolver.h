#pragma once

#include "science/core/fieldslice.h"
#include <memory>
#include <string>

namespace Science
{
    // GPU 輸送ソルバーを CPU 参照実装と同じ問題で動かした結果。
    struct GpuTransportComparison
    {
        bool Ran = false;
        std::string Error;
        int Steps = 0;
        int Cells = 0;
        double MaxAbsoluteDifference = 0.0; // GPU と CPU の最大差
        double MaxValue = 0.0;              // 比較の目安（場の最大値）
        double GpuMilliseconds = 0.0;       // タイムスタンプで測った GPU の実行時間
        double CpuMilliseconds = 0.0;
        double CpuTotal = 0.0;              // 総量（移流は非保存なので両者の一致を見る）
        double GpuTotal = 0.0;
    };

    // D3D12 の計算キューで比較を実行し、エディターは完了済みの結果を受け取る。
    class ComputeSolver
    {
    public:
        static constexpr int ElectricGridSide = 160;
        static bool AdvanceElectricField(int steps, double cellMeters, double frequencyHz, bool reset,
                                         std::shared_ptr<const FieldSlice>& preview, double& seconds, double& energy);
        static void RequestTransportComparison();
        static bool TransportComparisonPending();
        static bool PollTransportComparison(GpuTransportComparison& result);
        static void Shutdown();

    private:
        static GpuTransportComparison RunTransportComparison();
    };
}
