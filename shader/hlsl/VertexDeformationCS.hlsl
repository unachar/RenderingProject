#include "noise.hlsl"
#include "MeshletBounds.hlsli"
#include "DisplacementHeight.hlsli"

ByteAddressBuffer BaseVertices : register(t0);
Texture2D HeightMap : register(t1); // R（単チャンネル）。共通関数に渡すため float4 で宣言
SamplerState HeightSampler : register(s0);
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

float3 PlaneSubdivisionWeights(uint faceIndex, uint corner, uint grid)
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

static const uint GeometryDisplacement = 1u;
static const uint GeometryTriangleList = 2u;
static const uint GeometryStaticDisplacement = 4u;
static const uint GeometryShared = 8u;
static const uint GeometryWorldContinuous = 16u;

// チャンク Plane 用：高さマップをワールド連続（非周期）でサンプルする（DisplacementHeight.hlsli）
static bool g_WorldContinuous = false;
static float g_HeightMean = 0.5f;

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
    uint width, height, mips;
    HeightMap.GetDimensions(0, width, height, mips);
    const float2 texel = 1.0f / float2(max(width, 1u), max(height, 1u));
    // 頂点の間隔より細かい凹凸は頂点では表せないので、間隔に合わせたミップで平均してから微分する
    const float2 delta = max(texel, float2(uvStep, uvStep));
    const float lod = clamp(log2(max(delta.x / texel.x, delta.y / texel.y)), 0.0f, (float)max(mips, 1u) - 1.0f);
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

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
    uint vertex = (group.x + group.y * 65535u) * 64u + thread;
    if (vertex >= Geometry.x)
    {
        return;
    }
    const bool useDisplacement = (Geometry.z & GeometryDisplacement) != 0;
    const bool triangleList = (Geometry.z & GeometryTriangleList) != 0;
    const bool staticDisplacement = (Geometry.z & GeometryStaticDisplacement) != 0;
    g_WorldContinuous = (Geometry.z & GeometryWorldContinuous) != 0;
    g_HeightMean = g_WorldContinuous ? DisplacementHeightMean(HeightMap, HeightSampler) : 0.5f;
    const uint grid = max(Geometry.w, 1u);
    uint address = vertex * Geometry.y;
    uint source = address;
    uint triangleBase = (vertex / 3) * 3 * Geometry.y;
    float3 weights = float3(1, 0, 0);
    if (grid > 1)
    {
        const uint trianglesPerFace = grid * grid;
        const uint faceIndex = vertex / 3;
        source = (faceIndex / trianglesPerFace) * 3 * Geometry.y;
        triangleBase = source;
        weights = PlaneSubdivisionWeights(faceIndex % trianglesPerFace, vertex % 3, grid);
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


