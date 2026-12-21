#pragma once

#include "pch.h"
#include "procedural/proceduraltextureparams.h"

struct StaticMeshData;

struct RaytracingGeometry
{
    // 現在の TLAS インスタンス順序に依存しない、エンティティとサブメッシュの識別情報。
    uint64_t SurfaceOwner = 0;
    ComPtr<ID3D12Resource> Vertices;
    ComPtr<ID3D12Resource> Indices;
    D3D12_VERTEX_BUFFER_VIEW VertexView{};
    D3D12_INDEX_BUFFER_VIEW IndexView{};
    UINT IndexCount = 0;
    const StaticMeshData* ClusterSource = nullptr;
    bool Deforming = false;
    uint64_t SkinVertexWriteVersion = 0; // Only known for the owned base skinning UAV.
    uint64_t SharedGeometryGeneration = 0;
    // VG のレイ用メッシュ（差分更新のアリーナ）の版。内容が変わると増え、BLAS のキーに入る。
    uint64_t StreamedRevision = 0;
    // スキニング出力（キャラクター等）。BLAS 頂点の 16bit 量子化をサイズ不明でも許可する。
    bool Skinned = false;
    // オブジェクト空間のバウンディング球半径。負値は不明（16bit 量子化の誤差判定ができないため 32bit のまま）。
    float ObjectRadius = -1.0f;
    bool CastShadow = true;
    // DXR 影でのマテリアルの扱い（MaterialShadowMode と同じ値）：0 なし / 1 不透明 / 2 アルファテスト / 3 透過率。
    // 2 / 3 はマテリアル対応の影レイ（RayShadowMaterial.hlsli）が UV・テクスチャ・光学定数から評価する。
    UINT ShadowMode = 1;
    float ShadowCutoff = 0.5f;
    bool TwoSidedShadow = false; // 透過率の影：裏向きの面も板として数える（両面マテリアル / 薄板）
    D3D12_RESOURCE_STATES VertexState = D3D12_RESOURCE_STATE_GENERIC_READ;
    D3D12_RESOURCE_STATES IndexState = D3D12_RESOURCE_STATE_GENERIC_READ;
    XMFLOAT4X4 World{};
    ComPtr<ID3D12Resource> Texture;
    int TextureIndex = -1;
    bool TextureAllowsComputeRead = false;
    UINT TextureResidentMip = 0;
    // マテリアルグラフの不透明度マスク（Dissolve など）を動的ベイクしたテクスチャ（RGBA16F、a = マスク）。
    // あれば影レイ / ガラスの表（RayShadowMaterial.hlsli）は Texture の代わりにこれを読む。null = Texture を使う
    ComPtr<ID3D12Resource> ShadowTexture;
    XMFLOAT4 BaseColor{1, 1, 1, 1};
    XMFLOAT4 Emission{};
    ComPtr<ID3D12Resource> EmissionTexture;
    UINT EmissionResidentMip = 0;
    // マテリアルグラフの発光が視点 / 時刻で変わるとき、動的ベイクの版（焼き直すたびに増える。0 = 静的）。
    // テクスチャのポインターは変わらないので、GI / Lumen のキャッシュ判定はこの値で中身の変化を検出する
    uint64_t EmissionRevision = 0;
    // 動的ベイクに差し替える前の発光（色 × 強度）。発光テクスチャを読まない経路（ガラス越し）で使う
    XMFLOAT4 BakedEmission{};
    // POM の高さマップ（反射の二次ヒットで UV のずれと凹凸法線に使う）。不透明マテリアルアセットのみ。
    ComPtr<ID3D12Resource> HeightTexture;
    UINT HeightResidentMip = 0;
    float ParallaxDepth = 0.0f;
    std::array<ProcStudio::TextureGpuParams, 3> Noise{};
    float NoiseNormalScale = 1.0f;
    // マテリアルグラフの描画時評価（反射の二次ヒットで、ラスターと同じ VM を評価する）。
    // GraphProgramID はプログラムのデータテクスチャの SRV 番号（-1 = なし）。
    // 範囲と乱数の種はラスターの ObjectBoundsCenter / ObjectBoundsExtents と同じ値。
    int GraphProgramID = -1;
    uint64_t GraphMaterial = 0; // マテリアルアセットのハンドル（グラフが読むテクスチャの一覧を引く）
    XMFLOAT3 GraphBoundsCenter{};
    XMFLOAT3 GraphBoundsExtents{};
    bool GraphHasBounds = false;
    UINT GraphSeed = 0;
    bool GraphHasSeed = false;
    float Roughness = 0.5f;
    float Metallic = 0.0f;
    UINT MediumID = 0;
    float IOR = 1.5f;
    float Transmission = 0.0f;
    float TransmissionRoughness = 0.02f;
    float Fresnel = 0.04f;
    bool UsesAssetMaterial = false;
    XMFLOAT3 Absorption{};
    float Thickness = 0.01f;
};

vector<RaytracingGeometry> GatherRaytracingGeometry();

