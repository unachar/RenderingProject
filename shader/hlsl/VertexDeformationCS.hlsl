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
};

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
    return SampleDisplacementHeight(HeightMap, HeightSampler, uv, lod, g_WorldContinuous, g_HeightMean);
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
    const float3 tangentU = dPdu + normal * dhdu;
    const float3 tangentV = dPdv + normal * dhdv;
    float3 result = cross(tangentU, tangentV);
    if (dot(result, result) <= 1e-20f)
    {
        return normal;
    }
    result = normalize(result);
    // UV の向き（鏡像）に依らず、元の法線と同じ側を向ける
    return dot(result, normal) < 0 ? -result : result;
}

struct FaceBasis
{
    float3 du;
    float3 dv;
    float uvStep;
};
groupshared FaceBasis SharedFace;

FaceBasis LoadFaceBasis(uint base, uint stride, float span, uint grid)
{
    float3 p0 = asfloat(BaseVertices.Load3(base));
    float2 t0 = asfloat(BaseVertices.Load2(base + 24));
    float2 d1 = (asfloat(BaseVertices.Load2(base + stride + 24)) - t0) * span;
    float2 d2 = (asfloat(BaseVertices.Load2(base + 2 * stride + 24)) - t0) * span;
    float det = d1.x * d2.y - d2.x * d1.y;
    FaceBasis basis = (FaceBasis)0;
    if (abs(det) > 1e-12f)
    {
        float3 scale = float3(span, 1, span);
        float3 e1 = (asfloat(BaseVertices.Load3(base + stride)) - p0) * scale;
        float3 e2 = (asfloat(BaseVertices.Load3(base + 2 * stride)) - p0) * scale;
        basis.du = (e1 * d2.y - e2 * d1.y) / det;
        basis.dv = (e2 * d1.x - e1 * d2.x) / det;
        basis.uvStep = 0.5f * max(length(d1), max(length(d2), length(d2 - d1))) / grid;
    }
    return basis;
}

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    const bool useDisplacement = (Geometry.z & GeometryDisplacement) != 0;
    const bool triangleList = (Geometry.z & GeometryTriangleList) != 0;
    const bool staticDisplacement = (Geometry.z & GeometryStaticDisplacement) != 0;
    const bool worldContinuous = (Geometry.z & GeometryWorldContinuous) != 0;
    const uint grid = max(Geometry.w, 1u);
    const float tileSpan = max(DisplacementPrevious.z, 1.0f);
    const uint firstVertex = (group.x + group.y * 65535u) * 64u;
    // Each source triangle emits 3 * grid^2 vertices. Multiples of eight
    // align every face boundary with a group, including partitioned meshes.
    const bool shareFace = useDisplacement && triangleList && (grid & 7u) == 0u;
    if (shareFace && thread == 1 && firstVertex < Geometry.x)
    {
        uint face = firstVertex / (3u * grid * grid);
        SharedFace = LoadFaceBasis(face * 3u * Geometry.y, Geometry.y, tileSpan, grid);
    }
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

    uint vertex = firstVertex + thread;
    if (vertex >= Geometry.x)
    {
        return;
    }
    g_WorldContinuous = worldContinuous;
    g_HeightMean = SharedHeightMean;
    g_HeightTexel = SharedHeightTexel;
    g_HeightMaxLod = SharedHeightMaxLod;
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
    position.xz *= tileSpan;
    float3 currentPosition = staticDisplacement ? position : DeformPosition(position, Current);
    float3 previousPosition = staticDisplacement ? position : DeformPosition(position, Previous);
    const float3 restNormal = dot(normal, normal) > 1e-16f ? normalize(normal) : float3(0, 1, 0);
    float3 currentNormal = staticDisplacement ? restNormal : DeformNormal(position, normal, Current);
    float3 previousNormal = staticDisplacement ? currentNormal : DeformNormal(position, normal, Previous);
    if (useDisplacement)
    {
        const float edgeGrid = DisplacementPrevious.y;
        const float2 roundedUv = round(uv);
        const bool2 edge = edgeGrid > 0 ? abs(uv - roundedUv) < 1e-6f : bool2(false, false);
        const float2 heightUv = float2(edge.x ? roundedUv.x : uv.x, edge.y ? roundedUv.y : uv.y) * tileSpan;
        const float2 currentUv = heightUv + Displacement.yz;
        const float2 previousUv = heightUv + float2(Displacement.w, DisplacementPrevious.x);
        const float height = SampleDisplacement(heightUv, Displacement.yz, edgeGrid, edge);
        const float previousHeight = staticDisplacement ? height :
            SampleDisplacement(heightUv, float2(Displacement.w, DisplacementPrevious.x), edgeGrid, edge);
        const float3 baseCurrentNormal = currentNormal;
        const float3 basePreviousNormal = previousNormal;
        currentPosition += baseCurrentNormal * (Displacement.x * height);
        previousPosition += basePreviousNormal * (Displacement.x * previousHeight);
        if (triangleList)
        {
            FaceBasis basis;
            [branch] if (shareFace)
                basis = SharedFace;
            else
                basis = LoadFaceBasis(triangleBase, Geometry.y, tileSpan, grid);
            if (basis.uvStep > 0)
            {
                const float3 dPdu = basis.du;
                const float3 dPdv = basis.dv;
                // 頂点の UV 間隔（細分化後）。これより細かい勾配はミップで均す
                const float uvStep = any(edge) ? (0.70710678f / edgeGrid) :
                    basis.uvStep;
                currentNormal = DisplacedNormal(baseCurrentNormal, dPdu, dPdv, currentUv, uvStep, Displacement.x);
                previousNormal = staticDisplacement ? currentNormal :
                    DisplacedNormal(basePreviousNormal, dPdu, dPdv, previousUv, uvStep, Displacement.x);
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


