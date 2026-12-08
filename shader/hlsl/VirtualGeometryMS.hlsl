#define SHADER_3D
#define SHADER_GPU_DRIVEN
#include "common.hlsl"
#include "GpuSceneCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
#include "VGGeometryDecode.hlsli"
// チャンク Plane の高さ（六角ストキャスティック）。高さマップの型は Texture2D<float>
#define DISPLACEMENT_HEIGHT_TEXTURE Texture2D<float>
#include "DisplacementHeight.hlsli"
#include "MeshNodeCulling.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t30);
ByteAddressBuffer Materials : register(t31);
StructuredBuffer<VirtualGeometryGPUCluster> Clusters : register(t33);
StructuredBuffer<VirtualGeometryGPUAsset> Assets : register(t34);
ByteAddressBuffer Triangles : register(t35);
ByteAddressBuffer Vertices : register(t36);
StructuredBuffer<VisibleVirtualCluster> Visible : register(t37);
ByteAddressBuffer Statistics : register(t38);
StructuredBuffer<uint4> Residency : register(t39);
ByteAddressBuffer GeometryPages[16384] : register(t0, space2);
Texture2D<float> DisplacementTextures[512] : register(t0, space1);
SamplerState DisplacementSampler : register(s0);

// 拡大表示の三角形だけ粗く塗るのは GBuffer の不透明描画だけ（Velocity は従来どおり 1×1）。
// mesh nodes（Work Graph）も同じルートシグネチャ（b6 の定数 6 個）なので同じく粗く塗る
#if !defined(VIRTUAL_GEOMETRY_VELOCITY)
#define VIRTUAL_GEOMETRY_COARSE_SHADING 1
#endif
// DepthExportFilter の値（C++ の MeshShaderRenderer と一致させる）
#define NATIVE_DEPTH_FILTER_ALL 0u       // すべてのマテリアルを描く
#define NATIVE_DEPTH_FILTER_EXPORTING 1u // 深度を出力する PS が要るマテリアル（POM あり）だけ描く
#define NATIVE_DEPTH_FILTER_PLAIN 2u     // 深度を出力しない PS で描けるマテリアル（POM なし）だけ描く
cbuffer MeshDebug : register(b6)
{
    uint LevelColors;
    float GeometryTime, PreviousGeometryTime;
    uint AlwaysSubdivideDisplacement;
    // 1 画素あたりのワールド長 [m] がこれより短い（拡大表示の）三角形を 2×2 の粗い画素レートで塗る。0 で無効。
    // Velocity 版は使わないが、定数の並びをそろえるため常に宣言する
    float CoarseShadingWorldPerPixel;
    // このパスで描くマテリアルの絞り込み（NATIVE_DEPTH_FILTER_*）
    uint DepthExportFilter;
}

// POM（ピクセル深度オフセット）を使うマテリアルか。使うなら深度を出力する PS で描く必要がある。
// MaterialSurface.hlsli の ApplyAssetParallaxEx が深度をずらすのは Parallax.x（深さ）> 0 のときだけなので、
// それ以外の条件は見ずに安全側（深度を出力する側）へ倒す。Parallax は素材ベクトル 150 番（LoadAssetMaterial と同じ）
bool NativeMaterialNeedsDepthExport(uint materialIndex)
{
    const float parallaxDepth =
        asfloat(Materials.Load(materialIndex * GPU_SCENE_MATERIAL_STRIDE + 64u + 150u * 16u));
    return parallaxDepth > 0.0f;
}

// このパスでそのマテリアルのクラスターを描くか
bool NativeMaterialInDepthFilter(uint materialIndex)
{
    if (DepthExportFilter == NATIVE_DEPTH_FILTER_ALL)
    {
        return true;
    }
    const bool exporting = NativeMaterialNeedsDepthExport(materialIndex);
    return DepthExportFilter == NATIVE_DEPTH_FILTER_EXPORTING ? exporting : !exporting;
}
#ifdef VIRTUAL_GEOMETRY_BINNED
cbuffer MaterialBin : register(b7)
{
    uint NativeBinOffset, NativeBinCount;
}
#endif
struct PrimitiveOutput
{
    bool Cull : SV_CullPrimitive;
#ifdef VIRTUAL_GEOMETRY_COARSE_SHADING
    uint ShadingRate : SV_ShadingRate;
#endif
};

#ifdef VIRTUAL_GEOMETRY_COARSE_SHADING
// 接近しても画素シェーダーの負荷が増えないよう、三角形ごとに画素レートを決める。
// 1 画素が覆うワールド長は 2w / (P11 × 画面の高さ)（w はクリップ座標の w = 視点からの奥行き）。
// 三角形のいちばん遠い頂点で判定するので、粗くなるのは三角形全体が十分に拡大されているときだけ。
// 拡大表示の面ではマテリアルの模様が画素より十分なめらかなので、2×2 で塗っても見た目はほとんど変わらない。
// 深度・輪郭（カバレッジ）は等倍のままなので、シルエットはぼけない。
uint CoarseShadingRate(float4 a, float4 b, float4 c)
{
    const uint rate1x1 = 0x0u; // D3D12_SHADING_RATE_1X1
    const uint rate2x2 = 0x5u; // D3D12_SHADING_RATE_2X2
    if (CoarseShadingWorldPerPixel <= 0.0f || ViewportSize.y <= 1.0f || Projection[1][1] <= 0.0f)
    {
        return rate1x1;
    }
    const float farthestDepth = max(a.w, max(b.w, c.w));
    if (!(farthestDepth > 0.0f))
    {
        return rate1x1;
    }
    const float worldPerPixel = 2.0f * farthestDepth / (Projection[1][1] * ViewportSize.y);
    return worldPerPixel < CoarseShadingWorldPerPixel ? rate2x2 : rate1x1;
}
#endif
#ifdef VIRTUAL_GEOMETRY_VELOCITY
struct MeshVertex
{
    float4 Position : SV_POSITION;
    float4 CurrentClip : TEXCOORD0;
    float4 PreviousClip : TEXCOORD1;
    nointerpolation uint MaterialFlags : TEXCOORD2;
};
#else
#define MeshVertex PSInput3D
#endif
struct NativeClusterTransform
{
    float4x4 WorldView;
    float4x4 WorldViewProjection;
    float4x4 PreviousWorldViewProjection;
    float3 CofactorX;
    float3 CofactorY;
    float3 CofactorZ;
    float DetSign;
    bool ValidNormalMatrix;
    uint MaterialFlags;
};

NativeClusterTransform BuildNativeClusterTransform(GPUInstanceData instance, uint materialFlags)
{
    NativeClusterTransform transform;
    transform.WorldView = mul(instance.World, View);
    transform.WorldViewProjection = mul(transform.WorldView, Projection);
    transform.PreviousWorldViewProjection = mul(instance.PreviousWorld, PreviousViewProjection);
    const float3 a = instance.World[0].xyz;
    const float3 b = instance.World[1].xyz;
    const float3 c = instance.World[2].xyz;
    transform.CofactorX = cross(b, c);
    transform.CofactorY = cross(c, a);
    transform.CofactorZ = cross(a, b);
    const float determinant = dot(a, transform.CofactorX);
    transform.DetSign = determinant < 0.0f ? -1.0f : 1.0f;
    transform.ValidNormalMatrix = abs(determinant) > 1e-8f;
    transform.MaterialFlags = materialFlags;
    return transform;
}

uint3 TriangleIndicesCached(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint pageSlot,
                            VGClusterStreams streams, uint primitiveIndex)
{
    if ((asset.Flags & 2u) != 0u)
    {
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(pageSlot)];
        if ((cluster.Flags & 0x10000u) != 0u)
        {
            return VGLoadTriangleCached(page, cluster.VertexOffset, streams, primitiveIndex);
        }
        return VGLoadU8x3(page, cluster.TriangleOffset + primitiveIndex * 3u);
    }
    return VGLoadU8x3(Triangles, asset.TriangleOffset + cluster.TriangleOffset + primitiveIndex * 3u);
}

uint3 TriangleIndices(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint primitiveIndex)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        if ((cluster.Flags & 0x10000u) != 0)
        {
            return VGLoadTriangle(page, cluster.VertexOffset, primitiveIndex);
        }
        return VGLoadU8x3(page, cluster.TriangleOffset + primitiveIndex * 3u);
    }
    return VGLoadU8x3(Triangles, asset.TriangleOffset + cluster.TriangleOffset + primitiveIndex * 3u);
}

uint VertexAddress(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    if ((asset.Flags & 2u) != 0)
    {
        return cluster.VertexOffset + index * 48;
    }
    return (asset.VertexOffset + cluster.VertexOffset + index) * 48;
}

uint3 VertexLoad3(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint address)
{
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        return GeometryPages[NonUniformResourceIndex(slot)].Load3(address);
    }
    return Vertices.Load3(address);
}

float3 NativeNormalCached(float3 normal, NativeClusterTransform transform)
{
    if (!transform.ValidNormalMatrix)
    {
        return float3(0, 1, 0);
    }
    const float3 transformed =
        normal.x * transform.CofactorX + normal.y * transform.CofactorY + normal.z * transform.CofactorZ;
    if (dot(transformed, transformed) <= 1e-12f)
    {
        return float3(0, 1, 0);
    }
    return normalize(transformed * transform.DetSign);
}

float3 NativePosition(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    if ((asset.Flags & 2u) != 0 && (cluster.Flags & 0x10000u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        return VGDecodePosition(page, cluster.VertexOffset, index);
    }
    return asfloat(VertexLoad3(asset, cluster, VertexAddress(asset, cluster, index)));
}

float3 NativeDebugColor(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, VisibleVirtualCluster item,
                        GPUInstanceData instance)
{
    uint id = item.ClusterIndex;
    if (LevelColors == 1)
    {
        return VirtualGeometryLevelColor(cluster.Level);
    }
    if (LevelColors == 3)
    {
        id = cluster.GroupIndex;
    }
    if (LevelColors == 4)
    {
        id = item.MaterialIndex;
    }
    if (LevelColors == 5)
    {
        return (cluster.Flags & 0x10000u) != 0 ? float3(0.1, 0.9, 0.3) : float3(0.9, 0.3, 0.1);
    }
    if (LevelColors == 6)
    {
        if ((asset.Flags & 2u) == 0)
        {
            return float3(0, 0.9, 0.3);
        }
        uint page = asset.VertexOffset + cluster.PageIndex;
        bool resident = Residency[page].z != 0;
        if (!resident)
        {
            return float3(1, 0, 0);
        }
        if (cluster.Level > 0)
        {
            return float3(1, 0.6, 0);
        }
        return float3(0, 0.9, 0.3);
    }
    if (LevelColors == 7)
    {
        return VirtualGeometryLevelColor((asset.Flags >> 16) & 3u);
    }
    if (LevelColors == 8)
    {
        bool moving = false;
        for (uint row = 0; row < 4; ++row)
        {
            moving = moving || any(instance.World[row] != instance.PreviousWorld[row]);
        }
        return moving ? float3(1, 0.5, 0) : float3(0, 0.7, 1);
    }
    if (LevelColors == 9)
    {
        return float3(0.04, 0.01, 0);
    }
    if (LevelColors == 10)
    {
        float error = saturate(cluster.LodError / (cluster.Bounds.w + 0.00001));
        return float3(error, 1 - error, 0);
    }
    if (LevelColors == 11)
    {
        id = instance.Entity;
    }
    id = (id ^ 61u) ^ (id >> 16);
    id *= 9u;
    id ^= id >> 4;
    id *= 0x27d4eb2du;
    id ^= id >> 15;
    return float3(id & 255u, (id >> 8) & 255u, (id >> 16) & 255u) / 255.0;
}
struct NativeVertex
{
    float3 Position, Normal;
    float2 UV;
    float4 Color;
};

NativeVertex ReadNativeVertexCached(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint pageSlot,
                                    VGClusterStreams streams, uint index, bool positionOnly)
{
    NativeVertex result = (NativeVertex)0;
    const uint address = VertexAddress(asset, cluster, index);
    if ((asset.Flags & 2u) != 0u)
    {
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(pageSlot)];
        if ((cluster.Flags & 0x10000u) != 0u)
        {
            result.Position = VGDecodePositionCached(page, cluster.VertexOffset, streams, index);
            if (!positionOnly)
            {
                result.Normal = VGDecodeNormalCached(page, cluster.VertexOffset, streams, index);
                result.UV = VGDecodeTexcoord0Cached(page, cluster.VertexOffset, streams, index);
                result.Color = VGDecodeColorCached(page, cluster.VertexOffset, streams, index);
            }
        }
        else
        {
            result.Position = asfloat(page.Load3(address));
            if (!positionOnly)
            {
                result.Normal = asfloat(page.Load3(address + 12));
                result.UV = asfloat(page.Load2(address + 24));
                result.Color = asfloat(page.Load4(address + 32));
            }
        }
    }
    else
    {
        result.Position = asfloat(Vertices.Load3(address));
        if (!positionOnly)
        {
            result.Normal = asfloat(Vertices.Load3(address + 12));
            result.UV = asfloat(Vertices.Load2(address + 24));
            result.Color = asfloat(Vertices.Load4(address + 32));
        }
    }
    return result;
}

float3 DisplacedPosition(NativeVertex vertex, float4 displacement, float time, GPUInstanceData instance,
                         float heightMean)
{
    if (displacement.x < 0 || displacement.x >= 512 || displacement.y == 0)
    {
        return vertex.Position;
    }
    const float3 normal = dot(vertex.Normal, vertex.Normal) > 1e-10 ? normalize(vertex.Normal) : float3(0, 1, 0);
    float2 uv = vertex.UV + frac(displacement.zw * time);
    float height;
    if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
    {
        // チャンク Plane：隣のタイルと同じ高さになるよう、タイルのワールド位置の UV で六角タイリングする
        // （VertexDeformationCS の SampleDisplacement と同じ式。影 / DXR の頂点と高さが一致する）
        uv += GpuInstanceChunkUvOffset(instance);
        const Texture2D<float> heightMap = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)];
        height = SampleDisplacementHeight(heightMap, DisplacementSampler, uv, 0, true, heightMean);
    }
    else
    {
        height = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)].SampleLevel(DisplacementSampler, uv, 0);
    }
    return vertex.Position + normal * (height * displacement.y);
}

MeshVertex MakeNativeVertex(NativeVertex input, float4 displacement, GPUInstanceData instance,
                            NativeClusterTransform transform, VirtualGeometryGPUAsset asset,
                            VirtualGeometryGPUCluster cluster, VisibleVirtualCluster item, float heightMean)
{
    MeshVertex vertex = (MeshVertex)0;
    const float3 position = DisplacedPosition(input, displacement, GeometryTime, instance, heightMean);
    const float4 localPosition = float4(position, 1.0f);
    vertex.Position = mul(localPosition, transform.WorldViewProjection);
#ifdef VIRTUAL_GEOMETRY_VELOCITY
    vertex.CurrentClip = vertex.Position;
    const float3 previous = DisplacedPosition(input, displacement, PreviousGeometryTime, instance, heightMean);
    vertex.PreviousClip = mul(float4(previous, 1.0f), transform.PreviousWorldViewProjection);
    vertex.MaterialFlags = transform.MaterialFlags;
#else
    const float4 world = mul(localPosition, instance.World);
    const float4 view = mul(localPosition, transform.WorldView);
    vertex.Normal = NativeNormalCached(input.Normal, transform);
    vertex.TexCoord = input.UV;
    vertex.Diffuse = input.Color;
    if (LevelColors != 0)
    {
        vertex.Diffuse.rgb = NativeDebugColor(asset, cluster, item, instance);
    }
    vertex.WorldPos = world.xyz;
    vertex.ViewPos = view.xyz;
    vertex.CameraPos = CameraPos;
    vertex.InstanceID = item.InstanceIndex;
#endif
    return vertex;
}

bool NativeBackFace(float3 a, float3 b, float3 c, GPUInstanceData instance)
{
    const float3 pa = mul(mul(float4(a, 1), instance.World), View).xyz;
    const float3 pb = mul(mul(float4(b, 1), instance.World), View).xyz;
    const float3 pc = mul(mul(float4(c, 1), instance.World), View).xyz;
    return dot(cross(pb - pa, pc - pa), pa) >= 0;
}

// ---- ディスプレイスメントの動的テッセレーション（Nanite Tessellation 相当）
//  ・辺ごとに「画面上の長さ」と「高さマップのテクセル数」から分割レベル（2^L 分割）を決める
//  ・辺のレベルは両端の頂点だけで決まる（向きに依らない）ので、隣の三角形 / クラスターと必ず一致する
//  ・三角形の内部はクラスター内の最大レベルで均一に分割し、元の辺上の頂点は辺のレベルに吸着させて
//    T 字の隙間を作らない（吸着で潰れた三角形は SV_CullPrimitive で捨てる）
//  ・L <= 3 は 1 パッチ（格子 2^L）、L > 3 は三角形を 4^(L-3) 個のパッチに割り、各パッチを格子 8 で出す
static const uint DisplacementMaxLevel = 7;     // 1 辺最大 128 分割
static const uint EdgeGrid = 128;               // 重心座標の整数単位（= 2^DisplacementMaxLevel）
static const uint PatchGridMax = 8;             // 1 メッシュグループの格子（45 頂点 / 64 三角形）
static const float DisplacementTargetEdgePixels = 3.0f;

bool DisplacementActive(float4 displacement)
{
    return displacement.x >= 0 && displacement.x < 512 && displacement.y != 0;
}

float2 DisplacementTextureSize(float4 displacement)
{
    uint width, height;
    DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)].GetDimensions(width, height);
    return float2(max(width, 1u), max(height, 1u));
}

// 辺の分割レベル（1〜DisplacementMaxLevel）。引数の順序を入れ替えても同じ値になる式だけを使う。
uint DisplacementEdgeLevel(float3 p0, float3 p1, float2 uv0, float2 uv1, GPUInstanceData instance, float2 textureSize)
{
    const float3 w0 = mul(float4(p0, 1), instance.World).xyz;
    const float3 w1 = mul(float4(p1, 1), instance.World).xyz;
    const float worldLength = length(w1 - w0);
    const float3 middle = (w0 + w1) * 0.5f;
    const bool orthographic = abs(Projection[3][3]) > 0.5f;
    const float divisor = orthographic ? 1.0f : max(length(middle - CameraPos), 0.001f);
    const float pixels = worldLength * abs(Projection[1][1]) * ViewportSize.y * 0.5f / divisor;
    const float texels = length((uv1 - uv0) * textureSize);
    float maxSegments = texels;
    if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
    {
        // チャンク Plane が複数メッシュレット（例: 8×8）に事前分割されていても、タイル全体での最大密度は
        // 元の 1 辺 128 分割と同等に揃え、近距離チャンクでの過剰テッセレーションを防ぐ。
        // Chebyshev 長（max(|du|, |dv|)）を使うため、対角辺も直交辺も同じ分割レベル上限に揃い対称性も保たれる。
        const float2 uvSpan = abs(uv1 - uv0);
        const float tileEdgeCap = max(128.0f * max(uvSpan.x, uvSpan.y), 2.0f);
        maxSegments = min(maxSegments, tileEdgeCap);
    }
    uint maxLevel = DisplacementMaxLevel;
    const uint encodedMaxLevel = GpuInstanceEncodedMaxDisplacementLevel(instance);
    if (encodedMaxLevel >= 2u)
    {
        maxLevel = min(maxLevel, encodedMaxLevel - 1u);
    }
    // 画面で細かすぎる分割も、高さマップの解像度・タイル密度上限を超える分割も無駄なので、小さい方に合わせる
    const float segments = min(pixels / DisplacementTargetEdgePixels, maxSegments);
    if (!(segments > 2.0f))
    {
        return 1; // 2 分割（奇数分割は吸着の向きがずれるため最小 2）
    }
    return (uint)clamp(ceil(log2(segments)), 1.0f, (float)maxLevel);
}

uint3 NativeTriangleLevels(NativeVertex a, NativeVertex b, NativeVertex c, GPUInstanceData instance, float2 size)
{
    return uint3(DisplacementEdgeLevel(a.Position, b.Position, a.UV, b.UV, instance, size),
                 DisplacementEdgeLevel(b.Position, c.Position, b.UV, c.UV, instance, size),
                 DisplacementEdgeLevel(c.Position, a.Position, c.UV, a.UV, instance, size));
}

uint DisplacementPatchCount(uint level)
{
    return level > 3 ? 1u << (2 * (level - 3)) : 1u;
}

uint DisplacementPatchGrid(uint level)
{
    return level >= 3 ? PatchGridMax : (1u << level);
}

// レベル 1 は 8 三角形/グループ（48 頂点・32 三角形）、レベル 2 は 4 三角形/グループ（60 頂点・64 三角形）に
// 詰め込んでグループ数とスレッドの遊びを減らす。レベル 3 以上は従来どおり 1 パッチ/グループ。
uint DisplacementMeshGroupCount(uint triangleCount, uint level)
{
    if (level == 0u)
    {
        return 1u;
    }
    if (level == 1u)
    {
        return (triangleCount + 7u) >> 3u;
    }
    if (level == 2u)
    {
        return (triangleCount + 3u) >> 2u;
    }
    return triangleCount * DisplacementPatchCount(level);
}

bool NativeClusterNeedsVelocity(GPUInstanceData instance, float4 displacement)
{
    if ((instance.Flags & 8u) != 0u)
    {
        return true;
    }
    [unroll] for (uint row = 0u; row < 4u; ++row)
    {
        if (any(instance.World[row] != instance.PreviousWorld[row]))
        {
            return true;
        }
    }
    if (DisplacementActive(displacement) && any(displacement.zw != 0.0f) && GeometryTime != PreviousGeometryTime)
    {
        return true;
    }
    return false;
}

struct NativeMeshPayload
{
    uint VisibleIndex;
    uint Subdivision; // 0 = テッセレーションなし、1〜7 = クラスター内の最大の辺レベル
};

#ifdef VIRTUAL_GEOMETRY_MESH_NODE
// Work Graph の mesh node（VirtualGeometryMeshNodes.hlsl）へ渡すレコード。
// 振り分けノードがクラスターごとに 1 件書き、メッシュグループ数を SV_DispatchGrid で指定する。
struct VGRasterRecord
{
    uint DispatchGrid : SV_DispatchGrid;
    uint VisibleIndex;
    uint Subdivision;
};
#endif

// 細分化レベルの判定用：位置と UV だけを読む（法線・色はデコードしない）
NativeVertex ReadNativeVertexPositionUV(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, uint index)
{
    NativeVertex result = (NativeVertex)0;
    result.Position = NativePosition(asset, cluster, index);
    if ((asset.Flags & 2u) != 0)
    {
        uint slot = Residency[asset.VertexOffset + cluster.PageIndex].x;
        ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(slot)];
        result.UV = (cluster.Flags & 0x10000u) != 0 ? VGDecodeTexcoord(page, cluster.VertexOffset, index, 0)
                                                    : asfloat(page.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    else
    {
        result.UV = asfloat(Vertices.Load2(VertexAddress(asset, cluster, index) + 24));
    }
    return result;
}

// クラスターの三角形のうち、このレーンが受け持つものの最大分割レベル（laneCount 本のレーンで分担）。
// 増幅シェーダーと mesh node の振り分けノードで共通。テッセレーションしないクラスターは 0
uint NativeLaneSubdivision(VisibleVirtualCluster item, VirtualGeometryGPUCluster cluster, uint lane, uint laneCount)
{
    uint level = 0;
    const float4 displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
    if (AlwaysSubdivideDisplacement != 0 && DisplacementActive(displacement))
    {
        const GPUInstanceData instance = Instances[item.InstanceIndex];
        if (GpuInstanceEncodedMaxDisplacementLevel(instance) == 1u)
        {
            return 0u;
        }
        const VirtualGeometryGPUAsset asset = Assets[item.Flags];
        const float2 size = DisplacementTextureSize(displacement);
        for (uint face = lane; face < cluster.TriangleCount; face += laneCount)
        {
            const uint3 indices = TriangleIndices(asset, cluster, face);
            const NativeVertex a = ReadNativeVertexPositionUV(asset, cluster, indices.x);
            const NativeVertex b = ReadNativeVertexPositionUV(asset, cluster, indices.y);
            const NativeVertex c = ReadNativeVertexPositionUV(asset, cluster, indices.z);
            const uint3 levels = NativeTriangleLevels(a, b, c, instance, size);
            level = max(level, max(levels.x, max(levels.y, levels.z)));
        }
    }
    return level;
}

#ifdef VIRTUAL_GEOMETRY_AMPLIFICATION
groupshared NativeMeshPayload NativePayload;
groupshared uint NativeClusterLevel;

[numthreads(32, 1, 1)] void Amplify(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
#ifdef VIRTUAL_GEOMETRY_BINNED
    const uint count = NativeBinCount;
    const uint offset = NativeBinOffset;
#else
    const uint count = Statistics.Load(4);
    const uint offset = 0;
#endif
    const uint localIndex = group.x + group.y * min(count, 65535u);
    uint triangleCount = 0u;
    bool emitVelocity = true;
    uint laneLevel = 0u;
    if (localIndex < count)
    {
        const VisibleVirtualCluster item = Visible[offset + localIndex];
        const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
        triangleCount = cluster.TriangleCount;
#ifdef VIRTUAL_GEOMETRY_VELOCITY
        const GPUInstanceData velocityInstance = Instances[item.InstanceIndex];
        const float4 velocityDisplacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
        emitVelocity = NativeClusterNeedsVelocity(velocityInstance, velocityDisplacement);
#else
        // 深度出力の有無で PS を分けて 2 回描くとき、このパスの対象外のマテリアルは描かない
        emitVelocity = NativeMaterialInDepthFilter(item.MaterialIndex);
#endif
        if (emitVelocity)
        {
            laneLevel = NativeLaneSubdivision(item, cluster, lane, 32);
        }
    }
    uint clusterLevel = WaveActiveMax(laneLevel);
    if (WaveGetLaneCount() < 32u)
    {
        if (lane == 0u)
        {
            NativeClusterLevel = 0u;
        }
        GroupMemoryBarrierWithGroupSync();
        if (WaveIsFirstLane() && clusterLevel != 0u)
        {
            InterlockedMax(NativeClusterLevel, clusterLevel);
        }
        GroupMemoryBarrierWithGroupSync();
        clusterLevel = NativeClusterLevel;
    }
    if (lane == 0u)
    {
        NativePayload.VisibleIndex = offset + localIndex;
        NativePayload.Subdivision = clusterLevel;
    }
    GroupMemoryBarrierWithGroupSync();
    uint meshGroups = 0u;
    if (localIndex < count && emitVelocity)
    {
        meshGroups = DisplacementMeshGroupCount(triangleCount, clusterLevel);
    }
    DispatchMesh(meshGroups, 1, 1, NativePayload);
}
#else

uint SnapEdgeCoordinate(uint coordinate, uint step)
{
    if (step <= 1)
    {
        return coordinate; // 最大レベル：内部の格子と同じ間隔なので吸着しない
    }
    const uint index = coordinate / step;
    const uint remainder = coordinate % step;
    // 分割数は常に偶数。最近接偶数への丸めで、逆向きに辿る隣の三角形と同じ点を選ぶ。
    const bool roundUp = remainder > step / 2 || (remainder == step / 2 && (index & 1u) != 0);
    return (index + (roundUp ? 1u : 0u)) * step;
}

// 元の辺（重心座標の 1 成分が 0）の上にある頂点を、その辺の分割レベルの格子へ吸着させる
uint3 SnapOriginalEdges(uint3 weight, uint3 edgeLevels)
{
    if (weight.z == 0 && weight.x != 0 && weight.y != 0) // 辺 AB
    {
        weight.x = SnapEdgeCoordinate(weight.x, EdgeGrid >> edgeLevels.x);
        weight.y = EdgeGrid - weight.x;
    }
    else if (weight.x == 0 && weight.y != 0 && weight.z != 0) // 辺 BC
    {
        weight.y = SnapEdgeCoordinate(weight.y, EdgeGrid >> edgeLevels.y);
        weight.z = EdgeGrid - weight.y;
    }
    else if (weight.y == 0 && weight.z != 0 && weight.x != 0) // 辺 CA
    {
        weight.z = SnapEdgeCoordinate(weight.z, EdgeGrid >> edgeLevels.z);
        weight.x = EdgeGrid - weight.z;
    }
    return weight;
}

// 中点分割を depth 回たどったパッチの 3 隅（重心座標、EdgeGrid 単位）。向きは元の三角形と同じ。
void PatchCorners(uint patch, uint depth, out uint3 first, out uint3 second, out uint3 third)
{
    first = uint3(EdgeGrid, 0, 0);
    second = uint3(0, EdgeGrid, 0);
    third = uint3(0, 0, EdgeGrid);
    for (uint level = 0; level < depth; ++level)
    {
        const uint child = (patch >> (2 * (depth - 1 - level))) & 3u;
        const uint3 ab = (first + second) / 2;
        const uint3 bc = (second + third) / 2;
        const uint3 ca = (third + first) / 2;
        if (child == 0)
        {
            second = ab;
            third = ca;
        }
        else if (child == 1)
        {
            first = ab;
            third = bc;
        }
        else if (child == 2)
        {
            first = ca;
            second = bc;
        }
        else
        {
            first = ab;
            second = bc;
            third = ca;
        }
    }
}

uint3 PatchWeight(uint2 coordinate, uint grid, uint3 first, uint3 second, uint3 third, uint3 edgeLevels)
{
    return SnapOriginalEdges(
        (first * (grid - coordinate.x - coordinate.y) + second * coordinate.x + third * coordinate.y) / grid,
        edgeLevels);
}

uint PatchVertexIndex(uint2 coordinate, uint grid)
{
    return coordinate.x * (2 * grid + 3 - coordinate.x) / 2 + coordinate.y;
}

uint2 PatchVertexCoordinates(uint index, uint grid)
{
    uint row = 0;
    uint rowLength = grid + 1;
    while (index >= rowLength)
    {
        index -= rowLength;
        --rowLength;
        ++row;
    }
    return uint2(row, index);
}

NativeVertex InterpolateNativeVertex(NativeVertex a, NativeVertex b, NativeVertex c, uint3 weight)
{
    const float3 bary = float3(weight) / EdgeGrid;
    NativeVertex result;
    result.Position = a.Position * bary.x + b.Position * bary.y + c.Position * bary.z;
    result.Normal = a.Normal * bary.x + b.Normal * bary.y + c.Normal * bary.z;
    result.UV = a.UV * bary.x + b.UV * bary.y + c.UV * bary.z;
    result.Color = a.Color * bary.x + b.Color * bary.y + c.Color * bary.z;
    return result;
}

void PatchTriangleCorners(uint index, uint grid, out uint2 pa, out uint2 pb, out uint2 pc)
{
    uint row = 0u;
    uint rowTriangles = 2u * grid - 1u;
    while (index >= rowTriangles)
    {
        index -= rowTriangles;
        rowTriangles -= 2u;
        ++row;
    }
    const uint column = index / 2u;
    pa = uint2(row, column);
    pb = pa + uint2(1u, 0u);
    pc = pa + uint2(0u, 1u);
    if ((index & 1u) != 0u)
    {
        pa = pb;
        pb += uint2(0u, 1u);
    }
}

// 頂点のクリップ座標（三角形のカリングで使う。パッチは最大 45 頂点、パック時は最大 60 頂点、クラスターは最大 64 頂点）
groupshared float4 NativeClip[64];
// クラスター頂点（mode 1 では最大 64 頂点を並列ロード、mode 2 では先頭 3 要素に対象三角形の 3 頂点を保持し VGPR を節約）
groupshared NativeVertex NativeClusterVertices[64];
// 0 = 通常クラスター, 1 = レベル 1〜2 の複数三角形パック, 2 = レベル 3 以上の単一パッチ, 3 = 空
groupshared uint NativeMode;
groupshared uint NativeVertexCount;
groupshared uint NativePrimitiveCount;
groupshared float2 NativeDispTexSize;
groupshared float NativeDispHeightMean;
groupshared uint3 PackedFaceIndices[8];
groupshared uint3 PackedFaceEdgeLevels[8];
groupshared uint3 NativeSingleEdgeLevels;
groupshared uint NativeSingleGrid;
groupshared uint NativeSingleDepth;
groupshared VGClusterStreams NativeCompressedStreams;

#ifdef VIRTUAL_GEOMETRY_MESH_NODE
// mesh node 版：増幅シェーダーのペイロードの代わりに、振り分けノードのレコードを受け取る（本体は共通）。
// 1 クラスター最大 124 三角形 × 256 パッチ = 31744 グループ
[Shader("node")]
[NodeLaunch("mesh")]
[NodeMaxDispatchGrid(32768, 1, 1)]
[NumThreads(64, 1, 1)]
[OutputTopology("triangle")]
[NodeId("VGRaster", 0)]
void VGRasterNode(DispatchNodeInputRecord<VGRasterRecord> nodeInput, uint3 group : SV_GroupID,
                  uint lane : SV_GroupIndex, out vertices MeshVertex outputVertices[64],
                  out indices uint3 outputTriangles[124], out primitives PrimitiveOutput primitiveOutput[124])
{
    NativeMeshPayload payload;
    payload.VisibleIndex = nodeInput.Get().VisibleIndex;
    payload.Subdivision = nodeInput.Get().Subdivision;
#else
[outputtopology("triangle")][numthreads(64, 1, 1)] void main(in payload NativeMeshPayload payload,
                                                             uint3 group : SV_GroupID, uint lane : SV_GroupIndex,
                                                             out vertices MeshVertex outputVertices[64],
                                                             out indices uint3 outputTriangles[124],
                                                             out primitives PrimitiveOutput primitiveOutput[124])
{
#endif
    const VisibleVirtualCluster item = Visible[payload.VisibleIndex];
    const VirtualGeometryGPUCluster cluster = Clusters[item.ClusterIndex];
    const GPUInstanceData instance = Instances[item.InstanceIndex];
    const VirtualGeometryGPUAsset asset = Assets[item.Flags];
    const float4 displacement = LoadSceneDisplacement(Materials, item.MaterialIndex);
    const uint materialFlags = Materials.Load(item.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40);
    const bool doubleSided = (materialFlags & 4u) != 0u;
    const uint level = min(payload.Subdivision, DisplacementMaxLevel);
    const bool hasDisplacement = DisplacementActive(displacement);
    const bool tessellate = level != 0u && hasDisplacement;
    const bool paged = (asset.Flags & 2u) != 0u;
    const bool compressed = paged && (cluster.Flags & 0x10000u) != 0u;
    const uint pageSlot = paged ? Residency[asset.VertexOffset + cluster.PageIndex].x : 0u;
    const NativeClusterTransform transform = BuildNativeClusterTransform(instance, materialFlags);
#ifdef VIRTUAL_GEOMETRY_VELOCITY
    // 変位が無い Velocity パスは位置しか使わないため、法線・UV・頂点色のデコードを省略する。
    const bool positionOnlyVertex = !hasDisplacement;
#else
    const bool positionOnlyVertex = false;
#endif

    // 高さマップ情報と圧縮ストリーム記述子をグループ先頭レーンだけで 1 回取得する。
    if (hasDisplacement || compressed)
    {
        if (lane == 0u)
        {
            if (hasDisplacement)
            {
                const Texture2D<float> heightMap = DisplacementTextures[NonUniformResourceIndex((uint)displacement.x)];
                uint width, height, mips;
                heightMap.GetDimensions(0, width, height, mips);
                NativeDispTexSize = float2(max(width, 1u), max(height, 1u));
                if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
                {
                    const float maxLod = (float)max(mips, 1u) - 1.0f;
                    NativeDispHeightMean = heightMap.SampleLevel(DisplacementSampler, float2(0.5f, 0.5f), maxLod).r;
                }
                else
                {
                    NativeDispHeightMean = 0.5f;
                }
            }
            else
            {
                NativeDispTexSize = float2(1.0f, 1.0f);
                NativeDispHeightMean = 0.5f;
            }
            if (compressed)
            {
                ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(pageSlot)];
                NativeCompressedStreams = VGLoadClusterStreams(page, cluster.VertexOffset);
            }
        }
        GroupMemoryBarrierWithGroupSync();
    }

    const float2 dispTexSize = hasDisplacement ? NativeDispTexSize : float2(1.0f, 1.0f);
    const float dispHeightMean = hasDisplacement ? NativeDispHeightMean : 0.5f;
    VGClusterStreams streams = (VGClusterStreams)0;
    if (compressed)
    {
        streams = NativeCompressedStreams;
    }

    uint singlePatch = 0u;
    uint packedFacesPerGroup = 1u;
    uint packedFirstFace = 0u;
    uint packedGroupFaces = 0u;
    uint packedSubGrid = 0u;
    uint packedVertsPerFace = 0u;
    uint packedTrisPerFace = 0u;

    if (tessellate && level <= 2u)
    {
        packedFacesPerGroup = level == 1u ? 8u : 4u;
        packedFirstFace = group.x * packedFacesPerGroup;
        packedGroupFaces = packedFirstFace < cluster.TriangleCount
            ? min(packedFacesPerGroup, cluster.TriangleCount - packedFirstFace)
            : 0u;
        packedSubGrid = 1u << level;
        packedVertsPerFace = (packedSubGrid + 1u) * (packedSubGrid + 2u) / 2u;
        packedTrisPerFace = packedSubGrid * packedSubGrid;
        if (lane < min(cluster.VertexCount, 64u))
        {
            NativeClusterVertices[lane] =
                ReadNativeVertexCached(asset, cluster, pageSlot, streams, lane, positionOnlyVertex);
        }
        // 先に共有メモリへ積んだクラスター頂点を再利用し、辺レベル計算での再デコードを省く。
        GroupMemoryBarrierWithGroupSync();
        if (lane < packedGroupFaces)
        {
            const uint3 indices = TriangleIndicesCached(asset, cluster, pageSlot, streams, packedFirstFace + lane);
            PackedFaceIndices[lane] = indices;
            const NativeVertex fa = NativeClusterVertices[indices.x];
            const NativeVertex fb = NativeClusterVertices[indices.y];
            const NativeVertex fc = NativeClusterVertices[indices.z];
            PackedFaceEdgeLevels[lane] =
                min(NativeTriangleLevels(fa, fb, fc, instance, dispTexSize), uint3(level, level, level));
        }
        if (lane == 0u)
        {
            if (packedGroupFaces != 0u)
            {
                NativeMode = 1u;
                NativeVertexCount = packedGroupFaces * packedVertsPerFace;
                NativePrimitiveCount = packedGroupFaces * packedTrisPerFace;
            }
            else
            {
                NativeMode = 3u;
                NativeVertexCount = 0u;
                NativePrimitiveCount = 0u;
            }
        }
    }
    else if (tessellate)
    {
        const uint clusterPatches = DisplacementPatchCount(level);
        const uint face = group.x / clusterPatches;
        singlePatch = group.x % clusterPatches;
        if (lane == 0u)
        {
            if (face >= cluster.TriangleCount)
            {
                NativeMode = 3u;
                NativeVertexCount = 0u;
                NativePrimitiveCount = 0u;
                NativeSingleGrid = 0u;
                NativeSingleDepth = 0u;
                NativeSingleEdgeLevels = uint3(0u, 0u, 0u);
            }
            else
            {
                const uint3 indices = TriangleIndicesCached(asset, cluster, pageSlot, streams, face);
                const NativeVertex singleA =
                    ReadNativeVertexCached(asset, cluster, pageSlot, streams, indices.x, positionOnlyVertex);
                const NativeVertex singleB =
                    ReadNativeVertexCached(asset, cluster, pageSlot, streams, indices.y, positionOnlyVertex);
                const NativeVertex singleC =
                    ReadNativeVertexCached(asset, cluster, pageSlot, streams, indices.z, positionOnlyVertex);
                NativeClusterVertices[0] = singleA;
                NativeClusterVertices[1] = singleB;
                NativeClusterVertices[2] = singleC;
                const uint3 edgeLevels =
                    min(NativeTriangleLevels(singleA, singleB, singleC, instance, dispTexSize), uint3(level, level, level));
                const uint faceLevel = max(edgeLevels.x, max(edgeLevels.y, edgeLevels.z));
                const uint depth = faceLevel > 3u ? faceLevel - 3u : 0u;
                const uint grid = DisplacementPatchGrid(faceLevel);
                const bool keepPatch = singlePatch < DisplacementPatchCount(faceLevel);
                NativeSingleEdgeLevels = edgeLevels;
                NativeSingleGrid = grid;
                NativeSingleDepth = depth;
                if (keepPatch)
                {
                    NativeMode = 2u;
                    NativeVertexCount = (grid + 1u) * (grid + 2u) / 2u;
                    NativePrimitiveCount = grid * grid;
                }
                else
                {
                    NativeMode = 3u;
                    NativeVertexCount = 0u;
                    NativePrimitiveCount = 0u;
                }
            }
        }
    }
    else if (lane == 0u)
    {
        NativeMode = 0u;
        NativeVertexCount = cluster.VertexCount;
        NativePrimitiveCount = cluster.TriangleCount;
    }

    // SetMeshOutputCounts の直前に mode 分岐を置かない（LLVM のジャンプスレッドによる複製・非支配エラーを防ぐ）。
    GroupMemoryBarrierWithGroupSync();
    const uint vertexCount = NativeVertexCount;
    const uint primitiveCount = NativePrimitiveCount;
    SetMeshOutputCounts(vertexCount, primitiveCount);
    const uint mode = NativeMode;
    if (mode == 3u)
    {
        return;
    }

    // MakeNativeVertex（六角変位サンプルを含む）をシェーダー内で 1 か所に統一し、
    // Work Graph メッシュノードの命令サイズとレジスタ圧迫を抑える。
    const uint3 fullFirst = uint3(EdgeGrid, 0u, 0u);
    const uint3 fullSecond = uint3(0u, EdgeGrid, 0u);
    const uint3 fullThird = uint3(0u, 0u, EdgeGrid);
    uint3 singleFirst = fullFirst;
    uint3 singleSecond = fullSecond;
    uint3 singleThird = fullThird;
    if (mode == 2u)
    {
        PatchCorners(singlePatch, NativeSingleDepth, singleFirst, singleSecond, singleThird);
    }

    if (lane < vertexCount)
    {
        NativeVertex sourceVertex = (NativeVertex)0;
        if (mode == 0u)
        {
            sourceVertex = ReadNativeVertexCached(asset, cluster, pageSlot, streams, lane, positionOnlyVertex);
        }
        else if (mode == 1u)
        {
            const uint localFace = lane / packedVertsPerFace;
            const uint localVertex = lane % packedVertsPerFace;
            const uint3 indices = PackedFaceIndices[localFace];
            const NativeVertex fa = NativeClusterVertices[indices.x];
            const NativeVertex fb = NativeClusterVertices[indices.y];
            const NativeVertex fc = NativeClusterVertices[indices.z];
            const uint3 weight = PatchWeight(PatchVertexCoordinates(localVertex, packedSubGrid), packedSubGrid,
                                             fullFirst, fullSecond, fullThird, PackedFaceEdgeLevels[localFace]);
            sourceVertex = InterpolateNativeVertex(fa, fb, fc, weight);
        }
        else
        {
            const uint grid = NativeSingleGrid;
            const uint3 weight = PatchWeight(PatchVertexCoordinates(lane, grid), grid, singleFirst, singleSecond,
                                             singleThird, NativeSingleEdgeLevels);
            sourceVertex = InterpolateNativeVertex(NativeClusterVertices[0], NativeClusterVertices[1],
                                                   NativeClusterVertices[2], weight);
        }
        const MeshVertex vertex =
            MakeNativeVertex(sourceVertex, displacement, instance, transform, asset, cluster, item, dispHeightMean);
        outputVertices[lane] = vertex;
        NativeClip[lane] = vertex.Position;
    }

    GroupMemoryBarrierWithGroupSync();

    for (uint primitiveIndex = lane; primitiveIndex < primitiveCount; primitiveIndex += 64u)
    {
        uint3 corners3 = uint3(0u, 0u, 0u);
        bool degenerate = false;
        if (mode == 0u)
        {
            corners3 = TriangleIndicesCached(asset, cluster, pageSlot, streams, primitiveIndex);
        }
        else
        {
            uint grid = NativeSingleGrid;
            uint localTri = primitiveIndex;
            uint vertexBase = 0u;
            uint3 firstCorner = singleFirst;
            uint3 secondCorner = singleSecond;
            uint3 thirdCorner = singleThird;
            uint3 edgeLevels = NativeSingleEdgeLevels;
            if (mode == 1u)
            {
                const uint localFace = primitiveIndex / packedTrisPerFace;
                localTri = primitiveIndex % packedTrisPerFace;
                vertexBase = localFace * packedVertsPerFace;
                grid = packedSubGrid;
                firstCorner = fullFirst;
                secondCorner = fullSecond;
                thirdCorner = fullThird;
                edgeLevels = PackedFaceEdgeLevels[localFace];
            }
            uint2 pa, pb, pc;
            PatchTriangleCorners(localTri, grid, pa, pb, pc);
            corners3 = vertexBase + uint3(PatchVertexIndex(pa, grid), PatchVertexIndex(pb, grid),
                                          PatchVertexIndex(pc, grid));
            const uint3 weightA = PatchWeight(pa, grid, firstCorner, secondCorner, thirdCorner, edgeLevels);
            const uint3 weightB = PatchWeight(pb, grid, firstCorner, secondCorner, thirdCorner, edgeLevels);
            const uint3 weightC = PatchWeight(pc, grid, firstCorner, secondCorner, thirdCorner, edgeLevels);
            degenerate = all(weightA == weightB) || all(weightB == weightC) || all(weightC == weightA);
        }
        outputTriangles[primitiveIndex] = corners3;
        primitiveOutput[primitiveIndex].Cull =
            degenerate || MeshNodeTriangleCulled(NativeClip[corners3.x], NativeClip[corners3.y], NativeClip[corners3.z],
                                                 ViewportSize, !doubleSided);
#ifdef VIRTUAL_GEOMETRY_COARSE_SHADING
        primitiveOutput[primitiveIndex].ShadingRate =
            CoarseShadingRate(NativeClip[corners3.x], NativeClip[corners3.y], NativeClip[corners3.z]);
#endif
    }
}
#endif

