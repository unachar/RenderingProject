#ifndef GPU_SCENE_COMMON_INCLUDED
#define GPU_SCENE_COMMON_INCLUDED
#define GPU_SCENE_MATERIAL_PARAMETER_VECTORS 195u
#define GPU_SCENE_INSTANCE_STRIDE 272u
#define GPU_SCENE_INSTANCE_MATERIAL_OFFSET 132u

// バイト単位のストライドとオフセットは gpuscenetypes.h で検証する。全行列は
// StructuredBuffer のメンバーも含め、DirectXMath の行ベクトル規約を使う。
struct GPUInstanceData
{
    row_major float4x4 World;
    row_major float4x4 PreviousWorld;
    uint MeshIndex;
    uint MaterialIndex;
    uint Flags;
    uint Entity;
    float4 BoundsCenter;
    float4 BoundsExtents;
    float4 LocalCenter;
    float4 LocalExtents;
    float4 LodDistances;
    uint LODGroupIndex;
    uint VirtualGeometryAssetIndex;
    uint2 VisibilityPadding;
    float4 ScienceEmission;
    float4 ScienceProperties;
};

struct GPUMeshData
{
    uint VertexAddressLow;
    uint VertexAddressHigh;
    uint IndexAddressLow;
    uint IndexAddressHigh;
    uint VertexCount;
    uint IndexCount;
    uint StartIndex;
    int BaseVertex;
    float4 BoundsCenter;
    float4 BoundsExtents;
};

struct GPUMaterialData
{
    float4 BaseColor;
    float4 Surface;
    uint AlbedoTextureIndex;
    uint NormalTextureIndex;
    uint Flags;
    uint ShaderClass;
    uint ParameterVectorCount;
    uint ShaderMode;
    uint2 Padding;
    float4 ShadingParameters[GPU_SCENE_MATERIAL_PARAMETER_VECTORS];
};

// SM 5.1 の StructuredBuffer 要素は 2048 バイトまで。既存のマテリアルには
// 15 個のパーツ上書きと球面法線補間・ライブトゥーン拡張・頂点変位を含む3200バイトのキャッシュを生のSRVアクセスで扱う。
#define GPU_SCENE_MATERIAL_STRIDE 3200u
#define GPU_SCENE_DISPLACEMENT_OFFSET 3184u

float4 LoadSceneDisplacement(ByteAddressBuffer materials, uint materialId)
{
    return asfloat(materials.Load4(materialId * GPU_SCENE_MATERIAL_STRIDE + GPU_SCENE_DISPLACEMENT_OFFSET));
}

// 超解像のリアルタイム計算に使う、Displacement の式の VM プログラム（テクスチャ表の番号 + 1、0 = なし）。
// C++ の GPUMaterialData::RealtimeDetailProgram（オフセット 56）
uint LoadSceneRealtimeDetailProgram(ByteAddressBuffer materials, uint materialId)
{
    return materials.Load(materialId * GPU_SCENE_MATERIAL_STRIDE + 56u);
}

// インポスター置き換え（Flags ビット5 = アトラス準備済み。CPU は距離判定を行わない）。
//   LodDistances.w      : 切替距離
//   BoundsExtents.w / LocalExtents.w / asfloat(VisibilityPadding.x) : モデルのローカル AABB 中心
// 全セクションが同じ中心・距離を持つので、エンティティ内で判定が揃う。
#define GPU_INSTANCE_IMPOSTOR_READY 32u

// チャンク Plane（ワールド連続の高さ。Flags ビット6）。ビット5（インポスター）と同時には立たない。
//   BoundsExtents.w / LocalExtents.w : 高さマップの UV オフセット（タイルのワールド位置から。u, v）
// 高さは六角ストキャスティック・タイリングでサンプルする（VertexDeformationCS と同じ式）
#define GPU_INSTANCE_CHUNK_PLANE 64u
float2 GpuInstanceChunkUvOffset(GPUInstanceData instance)
{
    return float2(instance.BoundsExtents.w, instance.LocalExtents.w);
}
float3 GpuInstanceImpostorCenter(GPUInstanceData instance)
{
    float3 local = float3(instance.BoundsExtents.w, instance.LocalExtents.w, asfloat(instance.VisibilityPadding.x));
    return mul(float4(local, 1.0f), instance.World).xyz;
}

// 非チャンク Nanite ディスプレイスメントの最大辺分割レベル + 1（0 = 制限なし、1 = 分割なし、2..8 = 上限 1..7）。
// DXR BLAS（VertexDeformationCS）の 2 の累乗格子に揃え、拡大時の自己交差を防ぐ。
uint GpuInstanceEncodedMaxDisplacementLevel(GPUInstanceData instance)
{
    return instance.VisibilityPadding.y;
}

float4 LoadSceneMaterialVector(ByteAddressBuffer materials, uint materialId, uint vectorIndex)
{
    return asfloat(materials.Load4(materialId * GPU_SCENE_MATERIAL_STRIDE + 64u + vectorIndex * 16u));
}
#endif



