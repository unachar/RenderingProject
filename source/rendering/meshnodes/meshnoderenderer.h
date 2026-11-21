#pragma once
#include "pch.h"
#include <string>

// Work Graph の mesh node 検証用レンダラー（Agility SDK 1.715.0-preview）。
// 専用のオフスクリーンターゲットへ描画し、エディターの "Mesh Nodes" ウィンドウに表示する。
// 既存のシーン描画には触れない。
namespace MeshNodeRenderer
{
    struct Status
    {
        bool Supported = false; // デバイスが Work Graphs Tier 1.1 以上を報告している
        bool Ready = false;     // ステートオブジェクトとバッキングメモリの作成に成功した
        std::string Error;      // 初期化・実行の失敗理由（空なら問題なし）
        UINT64 BackingMemoryBytes = 0;
        UINT TileCount = 0;
        UINT64 DispatchedFrames = 0;
    };

    bool IsEnabled();
    void SetEnabled(bool enabled);
    const Status& GetStatus();
    // フレームグラフから毎フレーム呼ぶ。無効時は何もしない。
    void Execute(ID3D12GraphicsCommandList* commandList);
    void DrawDebug();
    void Shutdown();
} // namespace MeshNodeRenderer
