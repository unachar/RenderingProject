#pragma once
#include "gpuscenetypes.h"
#include <d3d12.h>
#include <vector>

class GpuScene
{
  public:
    static void Execute(ID3D12GraphicsCommandList* commands);
    static void Shutdown(); // 呼び出し側は GraphicsDevice のフェンス完了を待ち終わっている。
    static GPUInstanceID GetEntityInstance(uint32_t entity);
    static const vector<GPUInstanceID>& GetEntityInstances(uint32_t entity);
    static const vector<uint32_t>& CpuOpaqueStaticEntities();
    static ID3D12Resource* InstanceBuffer();
    static ID3D12Resource* MeshBuffer();
    static ID3D12Resource* MaterialBuffer();
    static ID3D12Resource* VisibilityBuffer();
    static const GpuSceneStatistics& Statistics();
    static const GPUInstanceData* GetInstance(GPUInstanceID id);
    // アセットマテリアル（実行時ハンドル）の GPU マテリアル番号。無ければ UINT32_MAX
    static uint32_t FindAssetMaterial(uint64_t runtimeHandle);
    // GPU マテリアル番号ごとの使われ方（GPU 不透明描画のインスタンスのみ）：bit0 = 通常の形状（頂点 / メッシュレット）、
    // bit1 = ネイティブ階層（Nanite）。マテリアルごとの専用 PSO を、使われる経路の分だけ作るために使う
    static void MaterialPathUsage(std::vector<uint8_t>& usage);
    // マテリアルグラフ（描画時評価・超解像のリアルタイム計算）を持たない、ネイティブ階層（Nanite）で描くマテリアル。
    // VM を含まない PS（VirtualGeometryPlainPS）で描いてよいもの。判定はシェーダーの MaterialGraphProgramSlot と同じ
    struct PlainMaterial
    {
        uint32_t Material = 0;
        bool NeedsDepthExport = false; // POM で深度をずらす（深度を出力する PS で描く）
    };
    static void PlainNativeMaterials(std::vector<PlainMaterial>& materials);
    static uint64_t InstanceHistoryGeneration(GPUInstanceID id);
    static uint32_t ResolveEntity(GPUInstanceID id, uint64_t generation);
    static void DrawDebug();
    // エンティティの全インスタンスが GPU 不透明描画（ビット2）の対象か。
    static bool EntityUsesGpuOpaque(uint32_t entity);
    // インポスター置き換えの準備状態を全インスタンスへ書く（ビット5・切替距離・モデル中心）。
    // 距離の判定は GPU（GPUOcclusionCS）が行う。値が変わった場合のみ転送対象になる。
    static void SetEntityImpostor(uint32_t entity, bool ready, const DirectX::XMFLOAT3& localCenter, float distance);
    // 移動中・頂点変形中・変位スクロール中のインスタンスが 1 件以上あるか（Velocity の静的スキップ判定用）。
    static bool HasDynamicVelocity();
};
