#pragma once
// エンティティを作らずに描く大量のインスタンス（Geometry Graph の草・岩・木など）。
// 1 組につき、マテリアルと位置を持つ「運び手」のエンティティが 1 つある。行列は形が変わったときだけ GPU へ送り、
// 視錐台カリングと描画は InstancingSystem が通常のバッチと同じ経路で行う
#include "componentmanager.h"
#include <memory>
#include <vector>

struct ProceduralInstanceSet
{
    EntityID Carrier = g_kINVALID_ENTITY;
    ComPtr<ID3D12Resource> VertexBuffer;
    D3D12_VERTEX_BUFFER_VIEW VertexBufferView{};
    UINT VertexCount = 0;
    uint64_t GeometryHash = 0;
    XMFLOAT3 BoundsCenter{}, BoundsExtents{};
    std::vector<XMFLOAT4X4> Transforms; // 運び手から見た位置

    // GPU 側（InstancingSystem が作り、更新する）
    ComPtr<ID3D12Resource> Input;  // GpuInstanceInput × 個数
    ComPtr<ID3D12Resource> Output; // カリング後の行列 × 個数
    XMFLOAT4X4 UploadedWorld{};
    bool Uploaded = false;

    // DXR に入れる近くのインスタンス（カメラが動いたときだけ選び直す）
    std::vector<uint32_t> RayInstances;
    XMFLOAT3 RayCenter{};
    size_t RayBudget = 0;

    // 組全体の範囲と内容の値（運び手から見た位置）。影の更新範囲の判断に使う
    XMFLOAT3 SetCenter{};
    float SetRadius = 0.0f;
    uint64_t ContentHash = 0;

    UINT64 GpuBytes() const;
    void UpdateSetBounds(); // Transforms と形を決めた後に 1 回呼ぶ
    bool GetWorldSphere(XMFLOAT3& center, float& radius) const;
    uint64_t ShadowKey(bool moving) const;
};

namespace ProceduralInstances
{
    using SetPtr = std::shared_ptr<ProceduralInstanceSet>;

    const std::vector<SetPtr>& Sets();
    void Add(SetPtr set);
    void Remove(const SetPtr& set); // GPU が使い終わるまで資源を保持してから解放する
    void Retain(ComPtr<ID3D12Resource> resource);
    void Collect();                 // フレームに 1 回
    void Shutdown();                // GPU の停止後に呼ぶ

    // レイトレーシングへ入れるインスタンス。全組の合計が budget に収まるよう、カメラに近いものを選ぶ
    const std::vector<uint32_t>& SelectForRays(ProceduralInstanceSet& set, const XMFLOAT3& camera, size_t budget);
}
