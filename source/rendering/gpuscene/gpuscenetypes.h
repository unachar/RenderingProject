#pragma once
#include <DirectXMath.h>
#include <cstdint>
#include <cstddef>
#include <array>

using GPUInstanceID = uint32_t;
using GPUMeshID = uint32_t;
using GPUMaterialID = uint32_t;
inline constexpr GPUInstanceID InvalidGPUInstanceID = UINT32_MAX;
inline constexpr uint32_t GpuSceneInitialCapacity = 1024;
inline constexpr uint32_t GpuSceneMaterialParameterVectors = 195; // +2：ライブトゥーン拡張（シェード / レイヤー）

enum class GpuSceneDirtyFlags : uint32_t
{
    None = 0,
    Transform = 1,
    Mesh = 2,
    Material = 4,
    Bounds = 8,
    ScienceSurface = 16,
    All = 31
};

inline GpuSceneDirtyFlags operator|(GpuSceneDirtyFlags first, GpuSceneDirtyFlags second)
{
    return static_cast<GpuSceneDirtyFlags>(static_cast<uint32_t>(first) | static_cast<uint32_t>(second));
}

struct GPUInstanceData
{
    DirectX::XMFLOAT4X4 World{};
    DirectX::XMFLOAT4X4 PreviousWorld{};
    uint32_t MeshIndex = 0;
    uint32_t MaterialIndex = 0;
    uint32_t Flags = 0; // ビット0は有効、1は視錐台、2は GPU 不透明描画、3は移動中、4はネイティブ階層の対象、
                        // 5はインポスターのアトラス準備済み（置き換えの距離判定は GPUOcclusionCS）。
                        // ビット5のとき LodDistances.w = 切替距離、BoundsExtents.w / LocalExtents.w /
                        // VisibilityPadding[0] = モデルのローカル中心。
    uint32_t Entity = UINT32_MAX;
    DirectX::XMFLOAT4 BoundsCenter{}; // ワールド空間の AABB。
    DirectX::XMFLOAT4 BoundsExtents{};
    DirectX::XMFLOAT4 LocalCenter{};
    DirectX::XMFLOAT4 LocalExtents{};
    DirectX::XMFLOAT4 LodDistances{}; // 既存コンポーネントの情報を維持し、新たな LOD 選択は行わない。
    uint32_t LODGroupIndex = UINT32_MAX;
    uint32_t VirtualGeometryAssetIndex = UINT32_MAX;
    uint32_t VisibilityPadding[2]{}; // [0] = インポスター時のローカル中心 z、[1] = 非チャンク変位の最大分割レベル + 1（0 = 制限なし）
    DirectX::XMFLOAT4 ScienceEmission{};
    DirectX::XMFLOAT4 ScienceProperties{};
};

struct GPUMeshData
{
    uint32_t VertexAddressLow = 0;
    uint32_t VertexAddressHigh = 0;
    uint32_t IndexAddressLow = 0;
    uint32_t IndexAddressHigh = 0;
    uint32_t VertexCount = 0;
    uint32_t IndexCount = 0;
    uint32_t StartIndex = 0;
    int32_t BaseVertex = 0;
    DirectX::XMFLOAT4 BoundsCenter{};
    DirectX::XMFLOAT4 BoundsExtents{};
};

struct GPUMaterialData
{
    DirectX::XMFLOAT4 BaseColor{1, 1, 1, 1};
    DirectX::XMFLOAT4 Surface{};
    uint32_t AlbedoTextureIndex = UINT32_MAX;
    uint32_t NormalTextureIndex = UINT32_MAX;
    uint32_t Flags = 0;
    uint32_t ShaderClass = 0;
    uint32_t ParameterVectorCount = 0;
    uint32_t ShaderMode = 0;
    // 超解像のリアルタイム計算：Displacement の式の VM プログラム（テクスチャ表の番号 + 1、0 = なし）。
    // HLSL：LoadSceneRealtimeDetailProgram（オフセット 56）
    uint32_t RealtimeDetailProgram = 0;
    uint32_t QuadSharing = 0; // VisibilityMaterialRate。0 の旧レコードは GPU 側で判定する。
    array<DirectX::XMFLOAT4, GpuSceneMaterialParameterVectors> ShadingParameters{};
    DirectX::XMFLOAT4 Displacement{-1, 0, 0, 0}; // texture descriptor, scale, UV scroll

};

static_assert(sizeof(GPUInstanceData) == 272);
static_assert(offsetof(GPUInstanceData, MaterialIndex) == 132);
static_assert(offsetof(GPUInstanceData, ScienceEmission) == 240);
static_assert(offsetof(GPUInstanceData, ScienceProperties) == 256);
static_assert(offsetof(GPUInstanceData, LODGroupIndex) == 224);
static_assert(offsetof(GPUInstanceData, VirtualGeometryAssetIndex) == 228);
static_assert(offsetof(GPUInstanceData, PreviousWorld) == 64);
static_assert(offsetof(GPUInstanceData, MeshIndex) == 128);
static_assert(offsetof(GPUInstanceData, BoundsCenter) == 144);
static_assert(offsetof(GPUInstanceData, LocalCenter) == 176);
static_assert(sizeof(GPUMeshData) == 64);
static_assert(sizeof(GPUMaterialData) == 3200); // HLSL: GPU_SCENE_MATERIAL_STRIDE
static_assert(offsetof(GPUMaterialData, ShadingParameters) == 64);
static_assert(offsetof(GPUMaterialData, RealtimeDetailProgram) == 56);
static_assert(offsetof(GPUMaterialData, QuadSharing) == 60);

struct GpuSceneStatistics
{
    uint32_t InstanceSlots = 0;
    uint32_t ActiveInstances = 0;
    uint32_t InstanceCapacity = 0;
    uint32_t Meshes = 0;
    uint32_t Materials = 0;
    uint32_t DirtyInstances = 0;
    uint32_t EntitiesProcessed = 0;
    uint64_t UploadedBytes = 0;
    uint64_t InstanceUploadedBytes = 0;
    uint64_t BufferMemoryBytes = 0;
    double UpdateCpuMilliseconds = 0;
};



