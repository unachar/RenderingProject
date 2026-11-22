#include "noise.hlsl"
#include "MeshletBounds.hlsli"
#include "DisplacementHeight.hlsli"

ByteAddressBuffer BaseVertices : register(t0);
Texture2D HeightMap : register(t1); // R（単チャンネル）。共通関数に渡すため float4 で宣言
SamplerState HeightSampler : register(s0);
// メッシュレット分割の表（C++ の CreateMeshletPartition）。Geometry.z のビット 5 が立っているときだけ読む
ByteAddressBuffer MeshletPartition : register(t2);
RWByteAddressBuffer CurrentVertices : register(u0);
RWByteAddressBuffer PreviousVertices : register(u1);

struct MotionData
{
    float4 AmplitudeAndPhase;
    float4 Parameters;
};

cbuffer DeformationConstants : register(b0)
{
    MotionData Current;
    MotionData Previous;
    uint4 Geometry;
    float4 Displacement;
    float4 DisplacementPrevious;
    // リアルタイム計算（DEFORMATION_REALTIME）：x = プログラムのテクスチャ表の番号、y = 高さの格子の先頭（要素）、
    // z = 格子の一辺（grid + 3）、w = 未使用
    uint4 Realtime;
    float4 RealtimeTime; // x = Time ノードの値
};

#ifdef DEFORMATION_REALTIME
// =====================================================================================================
// ディスプレイスメントのリアルタイム計算：高さマップの代わりに、マテリアルグラフの式（VM プログラム）を評価する。
// 高さがテクスチャの解像度に依存しない。式の評価は重いので、次の 2 段に分ける：
//  1. BuildHeightLattice：元の三角形ごとの格子点（細分化の頂点 + 外周 1 点）で式を 1 回ずつ評価して HeightLattice に置く。
//     非インデックスの三角形リストでは同じ頂点が約 6 回現れ、法線には 4 点の差分も要るので、頂点ごとに評価すると
//     1 格子点あたり約 30 回になる。格子にすると約 2 回（外周と三角形の外側の半分を含む）で済む
//  2. main：頂点の高さと、隣の格子点の差分（中心差分）から法線を作る。式は評価しない。
//     ただし LOD の継ぎ目の頂点（edge）は粗い格子に合わせるので、従来どおりその場で式を評価する（外周の頂点だけ）
// 頂点（静的な地形）は形が変わったときしか作り直さないので、毎フレームの負荷にはならない
// =====================================================================================================
RWByteAddressBuffer HeightLattice : register(u2);

// ---- MaterialGraphVM.hlsli をスタンドアロンで使うための最小構成（MaterialGraphGpuCS と同じ）
static const float4x4 View = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 3, 1);
static const float4x4 Projection = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);

float3 SafeNormalizeCommon(float3 value, float3 fallback)
{
    const float lengthSquared = dot(value, value);
    return lengthSquared > 1e-12f ? value * rsqrt(lengthSquared) : fallback;
}

float3 SurfaceViewDirectionCommon(float3 worldPosition, float3 cameraPosition)
{
    return float3(0, 0, -1);
}

#ifdef RP_BINDLESS
#undef RP_BINDLESS
#endif
#define RP_BINDLESS 0
#include "MaterialTextureHeap.hlsli" // AssetTextureHeap（t0, space1）：プログラムと、式が読むテクスチャ
#define MG_VM_STANDALONE
#define MG_VM_PROGRAM_TEXTURE LoadMaterialTexture(Realtime.x)
#define MG_VM_TIME_OVERRIDE RealtimeTime.x
#include "MaterialGraphVM.hlsli"

// 高さの式を UV で評価する。ベイク（MaterialGraphGpuCS のモード 4、PlanePoint）と同じ入力にするので、
// 焼いた高さマップと同じ値になる。UV は 0〜1 の外も連続に続く（タイルを繰り返さない）
float EvaluateRealtimeHeight(float2 uv)
{
    MaterialGraphVmInput input;
    input.FaceSign = 1;
    input.DepthSeparation = 1e20f;
    input.WorldPos = float3(uv.x * 2 - 1, 1 - uv.y * 2, 0);
    input.Normal = float3(0, 0, -1);
    input.CameraPos = input.WorldPos + float3(0, 0, -3);
    input.UV = uv;
    input.VertexColor = float4(1, 1, 1, 1);
    input.ObjectToWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    input.BoundsCenter = float3(0, 0, 0);
    input.BoundsExtents = float3(1, 1, 1);
    input.InstanceRandom = 0.5f;
    input.PixelPos = float2(0, 0);
    // プログラムの番号は MG_VM_PROGRAM_TEXTURE で渡すので、ここでは 0 以外なら何でもよい
    const MaterialGraphVmOutput graph = EvaluateMaterialGraphVm(1u, input, HeightSampler);
    const float height = graph.BaseColor.x;
    return isfinite(height) ? saturate(height) : 0.0f; // ベイク（16 ビット UNORM）と同じ範囲
}
#endif

float3 SpatialOffset(float3 position, MotionData motion, bool rest)
{
    float phase = rest ? 0 : motion.AmplitudeAndPhase.w;
    float frequency = motion.Parameters.x;
    float3 phases =
        float3(position.y * 0.73f + position.z, position.x + position.z * 0.61f, position.x * 0.83f + position.y) *
        frequency;
    int method = int(motion.Parameters.z);
    if (method == 0)
    {
        return sin(phases + phase);
    }
    if (method == 1)
    {
        return float3(cos(phases.y + phase), sin(phases.x + phase), sin(phases.z + phase));
    }
    float time = rest ? 0 : motion.Parameters.y;
    uint seed = asuint(motion.Parameters.w);
    return float3(DeformationNoise::Perlin(float2(position.y + time, position.z + 11.2f), frequency, seed),
                  DeformationNoise::Perlin(float2(position.x + time, position.z + 37.9f), frequency, seed),
                  DeformationNoise::Perlin(float2(position.x + 93.1f, position.y + time), frequency, seed));
}

float3 DeformPosition(float3 position, MotionData motion)
{
    return position + motion.AmplitudeAndPhase.xyz *
                          (SpatialOffset(position, motion, false) - SpatialOffset(position, motion, true));
}

float3 DeformNormal(float3 position, float3 normal, MotionData motion)
{
    normal = dot(normal, normal) > 1e-16f ? normalize(normal) : float3(0, 1, 0);
    float3 axis = abs(normal.y) > 0.9f ? float3(1, 0, 0) : float3(0, 1, 0);
    float3 tangent = normalize(cross(axis, normal));
    float3 bitangent = cross(normal, tangent);
    float stepSize = 0.001f / max(1.0f, motion.Parameters.x);
    float3 deltaT =
        DeformPosition(position + tangent * stepSize, motion) - DeformPosition(position - tangent * stepSize, motion);
    float3 deltaB = DeformPosition(position + bitangent * stepSize, motion) -
                    DeformPosition(position - bitangent * stepSize, motion);
    float3 transformed = cross(deltaT, deltaB);
    return dot(transformed, transformed) > 1e-16f ? normalize(transformed) : normal;
}

float3 TriSubdivisionWeights(uint faceIndex, uint corner, uint grid)
{
    // The first face in row r is r * (2 * grid - r).
    uint row = grid - (uint)ceil(sqrt((float)(grid * grid - faceIndex)));
    // Correct rounding at perfect-square row boundaries.
    const uint next = row + 1;
    row = next * (2 * grid - next) <= faceIndex ? next : row;
    faceIndex -= row * (2 * grid - row);
    uint2 coordinate = uint2(row, faceIndex / 2);
    if ((faceIndex & 1u) != 0)
    {
        coordinate += uint2(corner != 2, corner != 0);
    }
    else
    {
        coordinate += uint2(corner == 1, corner == 2);
    }
    const float2 weights = float2(coordinate) / grid;
    return float3(1 - weights.x - weights.y, weights);
}

// 表の大きさ（C++ の kPartitionGrid / kPartitionTables と一致させる）
static const uint PartitionGrid = 32u;
static const uint PartitionFaces = PartitionGrid * PartitionGrid;
static const uint PartitionTables = 4u;

uint PartitionHash(uint value)
{
    value ^= value >> 16;
    value *= 0x7feb352du;
    value ^= value >> 15;
    value *= 0x846ca68bu;
    value ^= value >> 16;
    return value;
}

// 重心座標の入れ替え（三角形の頂点の入れ替え）。0〜2 は巡回（向きを保つ）、3〜5 は鏡像（向きが反転する）。
// 一様な細分化は 3 辺に平行な線でできているので、どの入れ替えでも同じ格子に重なる（頂点・継ぎ目は変わらない）
float3 PermuteBarycentric(float3 weights, uint symmetry)
{
    switch (symmetry)
    {
    case 1u: return weights.yzx;
    case 2u: return weights.zxy;
    case 3u: return weights.xzy;
    case 4u: return weights.zyx;
    case 5u: return weights.yxz;
    default: return weights;
    }
}

float3 PlaneSubdivisionWeights(uint faceIndex, uint corner, uint grid, bool usePartition, uint baseFace, uint seed)
{
    // grid が 32 の倍数：32 分割のブロック（1024 三角形 = 16 メッシュレット）ごとに、不揃いな形に分けた表で並べる。
    // ブロックごとに表と対称変換をハッシュで選ぶので、隣り合うブロックやタイルで同じ形が並ばない
    if (usePartition && grid >= PartitionGrid && (grid % PartitionGrid) == 0u)
    {
        const uint blockGrid = grid / PartitionGrid;
        const uint block = faceIndex / PartitionFaces;
        const uint slot = faceIndex % PartitionFaces;
        const uint variant = PartitionHash(block ^ PartitionHash(baseFace ^ PartitionHash(seed)));
        const uint table = variant % PartitionTables;
        const uint symmetry = (variant / PartitionTables) % 6u;
        const uint microFace = MeshletPartition.Load((table * PartitionFaces + slot) * 4u);
        // 鏡像の入れ替えは三角形の向き（表裏）を反転させるので、頂点 1 と 2 を入れ替えて戻す
        const uint microCorner = symmetry >= 3u && corner != 0u ? 3u - corner : corner;
        const float3 micro = PermuteBarycentric(TriSubdivisionWeights(microFace, microCorner, PartitionGrid), symmetry);
        const float3 block0 = TriSubdivisionWeights(block, 0u, blockGrid);
        const float3 block1 = TriSubdivisionWeights(block, 1u, blockGrid);
        const float3 block2 = TriSubdivisionWeights(block, 2u, blockGrid);
        return block0 * micro.x + block1 * micro.y + block2 * micro.z;
    }
    // grid が 8 の倍数なら 8×8（= 64 三角形 = ちょうど 1 メッシュレット）の 2D パッチ単位に並べ、
    // BuildMeshletBounds の AABB を横長の帯ではなく密な 2D 領域にする。
    if (grid >= 8u && (grid & 7u) == 0u)
    {
        const uint macroGrid = grid >> 3u;
        const uint macroFace = faceIndex >> 6u;
        const uint microFace = faceIndex & 63u;
        const float3 macro0 = TriSubdivisionWeights(macroFace, 0u, macroGrid);
        const float3 macro1 = TriSubdivisionWeights(macroFace, 1u, macroGrid);
        const float3 macro2 = TriSubdivisionWeights(macroFace, 2u, macroGrid);
        const float3 micro = TriSubdivisionWeights(microFace, corner, 8u);
        return macro0 * micro.x + macro1 * micro.y + macro2 * micro.z;
    }
    return TriSubdivisionWeights(faceIndex, corner, grid);
}

static const uint GeometryDisplacement = 1u;
static const uint GeometryTriangleList = 2u;
static const uint GeometryStaticDisplacement = 4u;
static const uint GeometryShared = 8u;
static const uint GeometryWorldContinuous = 16u;
static const uint GeometryMeshletPartition = 32u;

// チャンク Plane 用：高さマップをワールド連続（非周期）でサンプルする（DisplacementHeight.hlsli）
static bool g_WorldContinuous = false;
static float g_HeightMean = 0.5f;
static float2 g_HeightTexel = float2(1.0f, 1.0f);
static float g_HeightMaxLod = 0.0f;

groupshared float SharedHeightMean;
groupshared float2 SharedHeightTexel;
groupshared float SharedHeightMaxLod;

float SampleHeightRaw(float2 uv, float lod)
{
#ifdef DEFORMATION_REALTIME
    return EvaluateRealtimeHeight(uv); // 式に解像度は無いので、ミップ（lod）もタイリングも使わない
#else
    return SampleDisplacementHeight(HeightMap, HeightSampler, uv, lod, g_WorldContinuous, g_HeightMean);
#endif
}

float SampleDisplacement(float2 uv, float2 scroll, float edgeGrid, bool2 edge)
{
    if (any(edge))
    {
        // Fine boundary vertices lie on the same segments as the coarsest tile.
        const bool alongV = edge.x;
        const float scaled = (alongV ? uv.y : uv.x) * edgeGrid;
        const float2 stepUV = alongV ? float2(0, 1) : float2(1, 0);
        const float2 start = uv - stepUV * (frac(scaled) / edgeGrid) + scroll;
        const float startHeight = SampleHeightRaw(start, 0);
        const float endHeight = SampleHeightRaw(start + stepUV / edgeGrid, 0);
        return lerp(startHeight, endHeight, frac(scaled));
    }
    return SampleHeightRaw(uv + scroll, 0);
}

// 高さマップの勾配から、ディスプレイスメント後の法線を作る（以前は法線が元の向きのままだった）。
//  P'(u, v) = P(u, v) + N * h(u, v) * scale → dP'/du = dP/du + N * scale * dh/du（dN/du は無視）
float3 NormalFromHeightGradient(float3 normal, float3 dPdu, float3 dPdv, float2 dhduv);

float3 DisplacedNormal(float3 normal, float3 dPdu, float3 dPdv, float2 uv, float uvStep, float scale)
{
    const float2 texel = g_HeightTexel;
    // 頂点の間隔より細かい凹凸は頂点では表せないので、間隔に合わせたミップで平均してから微分する
    const float2 delta = max(texel, float2(uvStep, uvStep));
    const float lod = clamp(log2(max(delta.x / texel.x, delta.y / texel.y)), 0.0f, g_HeightMaxLod);
    const float hu0 = SampleHeightRaw(uv - float2(delta.x, 0), lod);
    const float hu1 = SampleHeightRaw(uv + float2(delta.x, 0), lod);
    const float hv0 = SampleHeightRaw(uv - float2(0, delta.y), lod);
    const float hv1 = SampleHeightRaw(uv + float2(0, delta.y), lod);
    const float dhdu = (hu1 - hu0) / (2.0f * delta.x) * scale;
    const float dhdv = (hv1 - hv0) / (2.0f * delta.y) * scale;
    return NormalFromHeightGradient(normal, dPdu, dPdv, float2(dhdu, dhdv));
}

// dh/du・dh/dv（高さの倍率込み）から、変位後の法線を作る
float3 NormalFromHeightGradient(float3 normal, float3 dPdu, float3 dPdv, float2 dhduv)
{
    const float3 tangentU = dPdu + normal * dhduv.x;
    const float3 tangentV = dPdv + normal * dhduv.y;
    float3 result = cross(tangentU, tangentV);
    if (dot(result, result) <= 1e-20f)
    {
        return normal;
    }
    result = normalize(result);
    // UV の向き（鏡像）に依らず、元の法線と同じ側を向ける
    return dot(result, normal) < 0 ? -result : result;
}

#ifdef DEFORMATION_REALTIME
// 格子点 (i, j)：重み (1 - i/g - j/g, i/g, j/g)。i, j は -1〜grid + 1（外周 1 点は法線の中心差分用）
uint LatticeIndex(uint baseFace, int i, int j)
{
    const uint side = Realtime.z;
    return Realtime.y + baseFace * side * side + uint(i + 1) * side + uint(j + 1);
}

float LatticeHeight(uint baseFace, int i, int j)
{
    return asfloat(HeightLattice.Load(LatticeIndex(baseFace, i, j) * 4u));
}

// 1 スレッド = 1 格子点。元の三角形の UV を重みで補間し、式を 1 回だけ評価する
[numthreads(64, 1, 1)] void BuildHeightLattice(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    const uint grid = max(Geometry.w, 1u);
    const uint side = Realtime.z;
    const uint perFace = side * side;
    const uint faces = Geometry.x / (3u * grid * grid);
    const uint index = (group.x + group.y * 65535u) * 64u + thread;
    if (index >= faces * perFace)
    {
        return;
    }
    const uint baseFace = index / perFace;
    const uint local = index % perFace;
    const int i = int(local / side) - 1;
    const int j = int(local % side) - 1;
    if (i + j > int(grid) + 1)
    {
        return; // 三角形の外側で、どの頂点の差分にも使わない点
    }
    const uint source = baseFace * 3u * Geometry.y;
    const float2 uv0 = asfloat(BaseVertices.Load2(source + 24));
    const float2 uv1 = asfloat(BaseVertices.Load2(source + Geometry.y + 24));
    const float2 uv2 = asfloat(BaseVertices.Load2(source + 2u * Geometry.y + 24));
    const float wi = (float)i / (float)grid;
    const float wj = (float)j / (float)grid;
    const float2 uv = uv0 * (1.0f - wi - wj) + uv1 * wi + uv2 * wj;
    const float tileSpan = max(DisplacementPrevious.z, 1.0f);
    const float height = EvaluateRealtimeHeight(uv * tileSpan + Displacement.yz);
    HeightLattice.Store(LatticeIndex(baseFace, i, j) * 4u, asuint(height));
}
#endif

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    const bool useDisplacement = (Geometry.z & GeometryDisplacement) != 0;
    const bool triangleList = (Geometry.z & GeometryTriangleList) != 0;
    const bool staticDisplacement = (Geometry.z & GeometryStaticDisplacement) != 0;
    const bool worldContinuous = (Geometry.z & GeometryWorldContinuous) != 0;
    if (thread == 0)
    {
        if (useDisplacement)
        {
            uint width, height, mips;
            HeightMap.GetDimensions(0, width, height, mips);
            const float maxLod = (float)max(mips, 1u) - 1.0f;
            SharedHeightTexel = 1.0f / float2(max(width, 1u), max(height, 1u));
            SharedHeightMaxLod = maxLod;
            SharedHeightMean = worldContinuous
                ? HeightMap.SampleLevel(HeightSampler, float2(0.5f, 0.5f), maxLod).r
                : 0.5f;
        }
        else
        {
            SharedHeightTexel = float2(1.0f, 1.0f);
            SharedHeightMaxLod = 0.0f;
            SharedHeightMean = 0.5f;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    uint vertex = (group.x + group.y * 65535u) * 64u + thread;
    if (vertex >= Geometry.x)
    {
        return;
    }
    g_WorldContinuous = worldContinuous;
    g_HeightMean = SharedHeightMean;
    g_HeightTexel = SharedHeightTexel;
    g_HeightMaxLod = SharedHeightMaxLod;
    const uint grid = max(Geometry.w, 1u);
    uint address = vertex * Geometry.y;
    uint source = address;
    uint triangleBase = (vertex / 3) * 3 * Geometry.y;
    float3 weights = float3(1, 0, 0);
    if (grid > 1)
    {
        const uint trianglesPerFace = grid * grid;
        const uint faceIndex = vertex / 3;
        const uint baseFace = faceIndex / trianglesPerFace;
        source = baseFace * 3 * Geometry.y;
        triangleBase = source;
        // 形の選び方はタイルごとに変える（ワールド連続のタイルはオフセットが固定。スクロールする変位では使わない）
        const uint partitionSeed = worldContinuous && staticDisplacement
            ? (asuint(Displacement.y) * 0x9e3779b9u) ^ asuint(Displacement.z) : 0u;
        weights = PlaneSubdivisionWeights(faceIndex % trianglesPerFace, vertex % 3, grid,
                                          (Geometry.z & GeometryMeshletPartition) != 0u, baseFace, partitionSeed);
    }
    float3 position = asfloat(BaseVertices.Load3(source));
    float3 normal = asfloat(BaseVertices.Load3(source + 12));
    float2 uv = asfloat(BaseVertices.Load2(source + 24));
    if (grid > 1)
    {
        const uint b = source + Geometry.y;
        const uint c = b + Geometry.y;
        position = position * weights.x + asfloat(BaseVertices.Load3(b)) * weights.y +
                   asfloat(BaseVertices.Load3(c)) * weights.z;
        normal = normal * weights.x + asfloat(BaseVertices.Load3(b + 12)) * weights.y +
                 asfloat(BaseVertices.Load3(c + 12)) * weights.z;
        uv = uv * weights.x + asfloat(BaseVertices.Load2(b + 24)) * weights.y +
             asfloat(BaseVertices.Load2(c + 24)) * weights.z;
    }
    const float tileSpan = max(DisplacementPrevious.z, 1.0f);
    position.xz *= tileSpan;
    float3 currentPosition = staticDisplacement ? position : DeformPosition(position, Current);
    float3 previousPosition = staticDisplacement ? position : DeformPosition(position, Previous);
    const float3 restNormal = dot(normal, normal) > 1e-16f ? normalize(normal) : float3(0, 1, 0);
    float3 currentNormal = staticDisplacement ? restNormal : DeformNormal(position, normal, Current);
    float3 previousNormal = staticDisplacement ? currentNormal : DeformNormal(position, normal, Previous);
#ifdef DEFORMATION_REALTIME
    // 格子の読み出し：頂点の重みは格子点そのもの（i = w.y * grid、j = w.z * grid）
    // 分割しない（grid = 1）ときは weights を使わないので、三角形の頂点番号から格子点を決める
    const uint latticeFace = (vertex / 3u) / (grid * grid);
    const uint latticeCorner = vertex % 3u;
    const int latticeI = grid > 1u ? int(round(weights.y * grid)) : (latticeCorner == 1u ? 1 : 0);
    const int latticeJ = grid > 1u ? int(round(weights.z * grid)) : (latticeCorner == 2u ? 1 : 0);
    // 式に解像度は無いので、差分の間隔の下限（テクセル）は使わない
    g_HeightTexel = float2(1e-7f, 1e-7f);
    g_HeightMaxLod = 0.0f;
#endif
    if (useDisplacement)
    {
        const float edgeGrid = DisplacementPrevious.y;
        const float2 roundedUv = round(uv);
        const bool2 edge = edgeGrid > 0 ? abs(uv - roundedUv) < 1e-6f : bool2(false, false);
        const float2 heightUv = float2(edge.x ? roundedUv.x : uv.x, edge.y ? roundedUv.y : uv.y) * tileSpan;
        const float2 currentUv = heightUv + Displacement.yz;
        const float2 previousUv = heightUv + float2(Displacement.w, DisplacementPrevious.x);
#ifdef DEFORMATION_REALTIME
        // 継ぎ目（edge）の頂点だけ、粗い格子に合わせてその場で評価する。前フレームの値も同じ（スクロールは非対応）
        const float height = any(edge) ? SampleDisplacement(heightUv, Displacement.yz, edgeGrid, edge)
                                       : LatticeHeight(latticeFace, latticeI, latticeJ);
        const float previousHeight = height;
#else
        const float height = SampleDisplacement(heightUv, Displacement.yz, edgeGrid, edge);
        const float previousHeight = staticDisplacement ? height :
            SampleDisplacement(heightUv, float2(Displacement.w, DisplacementPrevious.x), edgeGrid, edge);
#endif
        const float3 baseCurrentNormal = currentNormal;
        const float3 basePreviousNormal = previousNormal;
        currentPosition += baseCurrentNormal * (Displacement.x * height);
        previousPosition += basePreviousNormal * (Displacement.x * previousHeight);
        if (triangleList)
        {
            // 元の三角形の位置と UV から dP/du・dP/dv を求める
            const float3 p0 = asfloat(BaseVertices.Load3(triangleBase));
            const float3 p1 = asfloat(BaseVertices.Load3(triangleBase + Geometry.y));
            const float3 p2 = asfloat(BaseVertices.Load3(triangleBase + 2 * Geometry.y));
            const float2 t0 = asfloat(BaseVertices.Load2(triangleBase + 24));
            const float2 t1 = asfloat(BaseVertices.Load2(triangleBase + Geometry.y + 24));
            const float2 t2 = asfloat(BaseVertices.Load2(triangleBase + 2 * Geometry.y + 24));
            const float3 e1 = (p1 - p0) * float3(tileSpan, 1.0f, tileSpan);
            const float3 e2 = (p2 - p0) * float3(tileSpan, 1.0f, tileSpan);
            const float2 d1 = (t1 - t0) * tileSpan;
            const float2 d2 = (t2 - t0) * tileSpan;
            const float determinant = d1.x * d2.y - d2.x * d1.y;
            if (abs(determinant) > 1e-12f)
            {
                const float3 dPdu = (e1 * d2.y - e2 * d1.y) / determinant;
                const float3 dPdv = (e2 * d1.x - e1 * d2.x) / determinant;
                // 頂点の UV 間隔（細分化後）。これより細かい勾配はミップで均す
                const float uvStep = any(edge) ? (0.70710678f / edgeGrid) :
                    (0.5f * max(length(d1), max(length(d2), length(d2 - d1))) / grid);
#ifdef DEFORMATION_REALTIME
                if (!any(edge))
                {
                    // 格子の中心差分（i 方向・j 方向）→ 連鎖律で UV の勾配へ。
                    // 1 格子の UV の変化は ei = d1 / grid、ej = d2 / grid（d1・d2 は元の三角形の UV の辺）
                    const float gi = 0.5f * (LatticeHeight(latticeFace, latticeI + 1, latticeJ) -
                                             LatticeHeight(latticeFace, latticeI - 1, latticeJ));
                    const float gj = 0.5f * (LatticeHeight(latticeFace, latticeI, latticeJ + 1) -
                                             LatticeHeight(latticeFace, latticeI, latticeJ - 1));
                    const float2 ei = d1 / grid;
                    const float2 ej = d2 / grid;
                    const float latticeDeterminant = ei.x * ej.y - ej.x * ei.y;
                    const float2 dhduv = abs(latticeDeterminant) > 1e-20f
                        ? float2(gi * ej.y - gj * ei.y, gj * ei.x - gi * ej.x) / latticeDeterminant
                        : float2(0.0f, 0.0f);
                    currentNormal = NormalFromHeightGradient(baseCurrentNormal, dPdu, dPdv, dhduv * Displacement.x);
                }
                else
                {
                    currentNormal = DisplacedNormal(baseCurrentNormal, dPdu, dPdv, currentUv, uvStep, Displacement.x);
                }
                previousNormal = currentNormal;
#else
                currentNormal = DisplacedNormal(baseCurrentNormal, dPdu, dPdv, currentUv, uvStep, Displacement.x);
                previousNormal = staticDisplacement ? currentNormal :
                    DisplacedNormal(basePreviousNormal, dPdu, dPdv, previousUv, uvStep, Displacement.x);
#endif
            }
        }
    }
    CurrentVertices.Store3(address, asuint(currentPosition));
    CurrentVertices.Store3(address + 12, asuint(currentNormal));
    const uint4 color = BaseVertices.Load4(source + 32);
    uv *= tileSpan;
    CurrentVertices.Store2(address + 24, asuint(uv));
    CurrentVertices.Store4(address + 32, color);
    if ((Geometry.z & GeometryShared) == 0u)
    {
        PreviousVertices.Store3(address, asuint(previousPosition));
        PreviousVertices.Store3(address + 12, asuint(previousNormal));
        PreviousVertices.Store2(address + 24, asuint(uv));
        PreviousVertices.Store4(address + 32, color);
    }
}

[numthreads(MeshletTriangleCount, 1, 1)] void BuildMeshletBounds(uint3 group : SV_GroupID,
                                                               uint thread : SV_GroupIndex)
{
    const uint meshlet = group.x + group.y * 65535u;
    const uint first = meshlet * MeshletElementCount;
    if (first + 2u >= Geometry.x)
    {
        return;
    }

    const uint triangleStart = first + thread * 3u;
    float3 low = MeshletBoundsLimit;
    float3 high = -MeshletBoundsLimit;
    if (triangleStart + 2u < Geometry.x)
    {
        [unroll] for (uint corner = 0; corner < 3; ++corner)
        {
            const float3 position = asfloat(CurrentVertices.Load3((triangleStart + corner) * Geometry.y));
            low = min(low, position);
            high = max(high, position);
        }
    }
    ReduceMeshletBounds(thread, low, high);
    if (thread == 0)
    {
        // The caller binds the bounds output to u1 for this dispatch.
        const uint address = meshlet * MeshletBoundsStride;
        PreviousVertices.Store4(address, asuint(float4(MeshletMinimum[0], 0.0f)));
        PreviousVertices.Store4(address + 16u, asuint(float4(MeshletMaximum[0], 0.0f)));
    }
}


