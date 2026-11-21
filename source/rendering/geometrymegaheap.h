#pragma once
#include "pch.h"

// =====================================================================================================
// GeometryMegaHeap：モデルの頂点・インデックスバッファを、大きな共有ヒープ（64 MiB）から切り出して作る。
//  ・従来は 1 ストリームごとに CreateCommittedResource（暗黙ヒープの確保とゼロ埋め）をしていたため、
//    メッシュ数 × ストリーム数（頂点 / インデックス / LOD 4 本 / 輪郭線 2 組）の確保がモデル配置の時間を占めていた
//  ・切り出したバッファも 1 本ずつ独立した ID3D12Resource（配置リソース）なので、既存の利用側
//    （リソースの同一性・GetGPUVirtualAddress・状態遷移・BLAS）はそのまま使える
//  ・ヒープは D3D12_HEAP_FLAG_CREATE_NOT_ZEROED（全域をアップロードで上書きするのでゼロ埋め不要）
//  ・リソースが破棄されると（最後の参照が外れると）領域を返す。GPU が使い終わるまで（フェンス）再利用しない
//  ・ヒープより大きいバッファ・ヒープを作れないときは、従来どおり committed で作る
// 作ったバッファは D3D12_RESOURCE_STATE_COMMON。どのスレッドから呼んでもよい。
// =====================================================================================================
namespace GeometryMegaHeap
{
    HRESULT CreateBuffer(ID3D12Device* device, UINT64 bytes, ComPtr<ID3D12Resource>& output,
                         const wchar_t* name = nullptr);

    struct Statistics
    {
        uint32_t Heaps = 0;
        uint64_t ReservedBytes = 0;   // ヒープの合計
        uint64_t UsedBytes = 0;       // 切り出し中（64 KiB 単位）
        uint64_t PendingFreeBytes = 0; // GPU の完了待ちの返却
        uint64_t Allocations = 0;     // 累計の切り出し
        uint64_t Releases = 0;        // 累計の返却
        uint64_t CommittedFallbacks = 0;
        double AllocationMilliseconds = 0.0; // 累計の作成時間
    };
    Statistics GetStatistics();
    bool& Enabled(); // false なら常に committed（比較計測用。環境変数 DX12_GEOMETRY_MEGAHEAP=0）
    void DrawDebug();
    void Shutdown();
} // namespace GeometryMegaHeap
