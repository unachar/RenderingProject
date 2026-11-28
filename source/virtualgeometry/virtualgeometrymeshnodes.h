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
        MeshletOpaque,   // メッシュレット経路（MeshletMeshNodes.hlsl）の GBuffer
        MeshletVelocity, // メッシュレット経路の速度バッファ
        GpuDrivenOpaque, // GPU 駆動 Opaque（GPUDrivenMeshNodes.hlsl）の GBuffer
        GpuDrivenVelocity, // GPU 駆動の速度バッファ
        GpuDrivenVisibility, // GPU 駆動のビジビリティバッファ
        GpuDrivenOccluder,   // GPU 駆動の遮蔽物の深度（背面カリング・カラーターゲットなし）
        TerrainGeometry,     // チャンク地形（TerrainMeshNodes.hlsl）の GBuffer
        TerrainVisibility,   // チャンク地形のビジビリティバッファ
        OpaqueNoDepth,       // GBuffer のうち POM の無いマテリアル（深度を出力しない PS。VRS の粗いシェーディングが効く）
        Count
    };

    struct Settings
    {
        bool Enabled = true;
        // 専用 PSO のピクセルシェーダーを区画に組み込む（実験的。PS の改名と mesh launch の上書きを使う。
        // 実機ではまだ確認していないため既定は無効）
        bool Specialization = false;
        // 経路ごとの有効・無効（Enabled が全体のスイッチ。どちらも true のときだけ使う）
        // 環境変数：DX12_MESH_NODES_VG / _MESHLET / _GPU_DRIVEN / _TERRAIN（0 = 無効、1 = 有効）
        bool VirtualGeometry = true; // Opaque / Velocity / Overdraw（VirtualGeometryMeshNodes.hlsl）
        bool Meshlet = true;         // MeshletOpaque / MeshletVelocity（MeshletMeshNodes.hlsl）
        bool GpuDriven = true;       // GpuDriven*（GPUDrivenMeshNodes.hlsl）
        bool Terrain = true;         // TerrainGeometry / TerrainVisibility（TerrainMeshNodes.hlsl）
    };

    // その経路で mesh nodes を使うか（全体のスイッチと経路ごとのスイッチの両方）
    bool PathEnabled(Variant variant);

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
        ComPtr<ID3DBlob> OpaqueNoDepthPixel; // 深度を出力しない版（無ければ OpaqueNoDepth は作らない）
        ComPtr<ID3DBlob> VelocityPixel;
        ComPtr<ID3DBlob> MeshletOpaquePixel;   // メッシュレット経路のピクセルシェーダー
        ComPtr<ID3DBlob> MeshletVelocityPixel;
        const wchar_t* PixelEntry = L"main"; // ピクセルシェーダーの入口名（地形のビジビリティは PSMain）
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
    // メッシュレット経路：BeginFrame の直後（MeshShaderRenderer::Prepare）に呼ぶ。メッシュレットの mesh nodes
    // （2 バリアント）の作成を依頼する。specialized = このフレームの専用 PSO のマテリアル（BuildMeshletMaterials。
    // 専用 PS の組み込みが無効のときは空でよい）
    void BeginMeshletFrame(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized);
    // GPU 駆動 Opaque：専用のルートシグネチャ（GPUDrivenRenderer の OpaqueRoot）と SM6 のピクセルシェーダーを登録する
    // （固定機能は不透明 PSO と同じ）。登録後、BeginGpuDrivenFrame で作成を依頼する
    void ConfigureGpuDriven(ID3D12RootSignature* root, ID3DBlob* pixel, ID3DBlob* velocityPixel, ID3DBlob* visibilityPixel,
                            DXGI_FORMAT visibilityFormat, ID3DBlob* occluderPixel);
    void BeginGpuDrivenFrame();
    // チャンク地形：MeshShaderPipeline の初期化で 1 回登録する（ルートシグネチャ・ピクセルシェーダー・固定機能は
    // 従来の AS/MS の PSO と同じ）。毎フレーム BeginTerrainFrame で未作成のバリアントの作成を依頼する
    struct TerrainDesc
    {
        ComPtr<ID3D12RootSignature> Root;
        ComPtr<ID3DBlob> GeometryPixel;   // GeometryPS（入口 main）
        ComPtr<ID3DBlob> VisibilityPixel; // MeshVisibilityPS（入口 PSMain）
        D3D12_BLEND_DESC Blend{};
        D3D12_RASTERIZER_DESC Rasterizer{};
        D3D12_DEPTH_STENCIL_DESC Depth{};
        D3D12_RT_FORMAT_ARRAY GeometryTargets{};
        D3D12_RT_FORMAT_ARRAY VisibilityTargets{};
        DXGI_FORMAT DepthFormat = DXGI_FORMAT_D32_FLOAT;
    };
    void ConfigureTerrain(const TerrainDesc& desc);
    void BeginTerrainFrame();
    // GPU 駆動 Opaque（GBuffer）：BeginGpuDrivenFrame の後に呼ぶ。specialized = このフレームの専用 PSO のマテリアル
    // （BuildGpuDrivenMaterials。専用 PS の組み込みが無効のときは空でよい）。組が変わったら裏で作り直す
    void UpdateGpuDrivenMaterials(const std::vector<MaterialGraphSpecialization::NativeMaterial>& specialized);
    bool Ready(Variant variant);
    // ルート引数・描画先・ビューポートを設定した状態で呼ぶ。maxClusters = トラバーサルの可視クラスター数の上限
    // （チャンク数を決める。実際の件数は GPU が読む）。
    // false なら何も記録していない（呼び出し側が従来の ExecuteIndirect で描く）
    //  initialize = false：同じコマンドリストで同じグラフを続けて発行するとき、SetProgram を省く
    //  launchFlags：地形だけ。ビット 0 = GPU のオブジェクトカリングの述語（ルート 9 = t0 space2 に結び付けたもの）を
    //  起動ノードが読み、0 ならタイルごと描かない（SetPredication の代わりにグラフの中で判定する）
    bool DispatchPipline(ID3D12GraphicsCommandList* list, Variant variant, uint32_t maxClusters,
                         bool initialize = true, uint32_t launchFlags = 0);
    // このフレームで実際に組み込んでいる専用マテリアル（区画 k + 1 = Materials[k]）
    const std::vector<uint32_t>& SpecializedMaterials();

    void DrawDebug();
    void Shutdown();
} // namespace VirtualGeometryMeshNodes

