#pragma once
#include "pch.h"
#include "materialgraphshader.h"
#include <string>
#include <vector>

// =====================================================================================================
// Virtual Geometry のラスタライズを Work Graph の mesh nodes で行う（Agility SDK 1.715.0-preview / Tier 1.1）。
//  従来：トラバーサル → マテリアルビン（4 パス + 並べ替えたクラスター列）→ ビン・専用 PSO ごとに ExecuteIndirect
//  mesh nodes：トラバーサル → DispatchGraph 1 回（VGClassify → マテリアル区画ごとの mesh node → ピクセルシェーダー）
//   ・入力はトラバーサルの DispatchMesh 引数を GPU 入力レコードとして直接読む（CPU は件数を知らなくてよい）
//   ・専用 PSO（MaterialGraphSpecialization）のマテリアルは、mesh node 配列の区画 k + 1 に専用のピクセルシェーダーで描く
//   ・ステートオブジェクトはワーカースレッドで作る。できるまで / 失敗したときは従来の経路で描く
// 使えないとき（Tier 1.1 未対応・DX12_MESH_NODES_PREVIEW 未設定・作成失敗）は従来の経路のまま。
// =====================================================================================================
namespace VirtualGeometryMeshNodes
{
    // 区画の数（汎用 + 専用 PSO の上限）。VirtualGeometryMeshNodes.hlsl の VG_SLOT_ARRAY_SIZE と一致させる
    inline constexpr uint32_t MaxSlots = 65;
    // トラバーサルの引数は x ≤ 65535、y = 切り上げ。振り分けノードの [NodeMaxDispatchGrid(65535, 256, 1)] に収まる件数
    // クラスターは 131070 個（振り分けノードの起動グリッド 65535 x 2）ずつのチャンクで処理する。
    // グリッドをこれ以上大きく宣言すると、NVIDIA のプレビュードライバーが CreateStateObject 中にデバイスを削除する
    // （VirtualGeometryMeshNodes.hlsl の VG_CHUNK_CLUSTERS と一致させる）
    inline constexpr uint32_t ChunkClusters = 65535u * 2u;
    inline constexpr uint32_t MaxChunks = 32;
    inline constexpr uint32_t MaxClusters = ChunkClusters * MaxChunks;

    enum class Variant : uint32_t
    {
        Opaque,   // GBuffer（1 回目 / 2 回目のオクルージョン）
        Velocity, // 速度バッファ
        Overdraw, // デバッグ表示（オーバードロー）
        Count
    };

    struct Settings
    {
        bool Enabled = true;
        // 専用 PSO のピクセルシェーダーを区画に組み込む（実験的。PS の改名と mesh launch の上書きを使う。
        // 実機ではまだ確認していないため既定は無効）
        bool Specialization = false;
    };

    struct VariantStatistics
    {
        bool Ready = false;
        bool Building = false;
        uint32_t Slots = 0; // 組み込んだ区画数（汎用を含む）
        uint64_t BackingBytes = 0;
        double BuildMilliseconds = 0.0;
        uint32_t Builds = 0;
        std::string Note;  // 専用 PSO を外して作り直した、など
        std::string Error; // 作成に失敗した理由（従来の経路で描いている）
    };

    struct Statistics
    {
        bool Supported = false;
        bool ActiveThisFrame = false;
        std::string Reason; // このフレームで使わなかった理由
        VariantStatistics Variants[static_cast<uint32_t>(Variant::Count)];
        uint64_t Dispatches = 0;
        uint64_t FallbackDispatches = 0;
    };

    // ステートオブジェクトの固定機能の設定（従来の PSO と同じもの）。MeshShaderRenderer の初期化で 1 回登録する
    struct PipelineDesc
    {
        ComPtr<ID3D12RootSignature> Root;
        ComPtr<ID3DBlob> OpaquePixel;
        ComPtr<ID3DBlob> VelocityPixel;
        D3D12_BLEND_DESC Blend{};
        D3D12_BLEND_DESC OverdrawBlend{};
        D3D12_RASTERIZER_DESC Rasterizer{};
        D3D12_DEPTH_STENCIL_DESC Depth{};
        D3D12_DEPTH_STENCIL_DESC VelocityDepth{};
        D3D12_DEPTH_STENCIL_DESC OverdrawDepth{};
        D3D12_RT_FORMAT_ARRAY Targets{};
        D3D12_RT_FORMAT_ARRAY VelocityTargets{};
        DXGI_FORMAT DepthFormat = DXGI_FORMAT_D32_FLOAT;
        DXGI_SAMPLE_DESC Sample{1, 0};
        UINT SampleMask = UINT_MAX;
    };
    void Configure(const PipelineDesc& desc);

    // 専用 PSO を作ったとき（MaterialGraphSpecialization のファクトリー、ワーカースレッド）に、その PS を登録する
    void RegisterSpecializedPixel(ID3D12PipelineState* pipeline, ID3DBlob* pixel);

    Settings& GetSettings();
    const Statistics& GetStatistics();

    // 毎フレーム（MeshShaderRenderer::Prepare）。完成したステートオブジェクトの入れ替え・作成の依頼を行う。
    //  specialized：このフレームの専用 PSO のマテリアル（BuildNativeMaterials）
    //  戻り値：このフレームの不透明（overdraw なら Overdraw）を mesh nodes で描けるか。true ならマテリアルビンは不要
    bool BeginFrame(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized, bool overdrawView,
                    uint32_t maxClusters);
    bool Ready(Variant variant);
    // ルート引数・描画先・ビューポートを設定した状態で呼ぶ。maxClusters = トラバーサルの可視クラスター数の上限
    // （チャンク数を決める。実際の件数は GPU が読む）。
    // false なら何も記録していない（呼び出し側が従来の ExecuteIndirect で描く）
    bool DispatchPipline(ID3D12GraphicsCommandList* list, Variant variant, uint32_t maxClusters);
    // このフレームで実際に組み込んでいる専用マテリアル（区画 k + 1 = Materials[k]）
    const std::vector<uint32_t>& SpecializedMaterials();

    void DrawDebug();
    void Shutdown();
} // namespace VirtualGeometryMeshNodes
