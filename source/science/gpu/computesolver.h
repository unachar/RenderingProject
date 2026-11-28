#pragma once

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

    // D3D12 の計算キュー（Async Compute）で科学計算のカーネルを動かす。描画フレームとは別のキューで実行し、完了を待つ。
    class ComputeSolver
    {
    public:
        // TransportProblem（transportreference.h）を GPU と CPU で解いて比べる。主スレッドから呼ぶ。
        static GpuTransportComparison RunTransportComparison();
        static void Shutdown();
    };
}
