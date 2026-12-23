#pragma once
// Geometry Graph の GPU 評価（D3D12）。描画とは別の Compute キューを使い、評価スレッドから呼ばれる。
// 手順は geometrynodes/geometrygpu.cpp と共通で、同じ手順を Vulkan で検証している
#include <string>

namespace GeometryGpuDevice
{
    // 環境変数 DX12_GEOMETRY_GPU=1 のときだけ使う。CPU と同じ結果になることを確かめてから有効にする
    void InitializeIfRequested();
    void Shutdown();
    const std::string& Status(); // 使っていない理由、または使っている状態
}
