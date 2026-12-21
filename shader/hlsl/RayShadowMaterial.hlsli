#ifndef RAY_SHADOW_MATERIAL_INCLUDED
#define RAY_SHADOW_MATERIAL_INCLUDED
// ============================================================================
// マテリアル対応の DXR 影レイ
//  ・Masked（アルファテスト）と半透明 / ガラス（透過率）の影キャスターを、シャドウマップではなく影レイで評価する
//  ・キャスターは TLAS の共通マスク 0x08 と種類別の 0x10 / 0x20 + FORCE_NON_OPAQUE（Raytracing::BuildScene）。
//    候補の三角形ごとに UV とベーステクスチャを読み、ラスターの ShadowMapPS / ShadowTransmissionPS と同じ式で評価する
//  ・メッシュ情報 / 頂点 / インデックス / テクスチャはガラス表（space12〜14、インスタンス番号 = 表の番号）を使う
// 使い方：RP_RAY_SHADOW_MATERIALS を定義し、表をルートシグネチャにバインドしたシェーダーだけが include する。
//  ・RSM_SCENE：走査する TLAS（既定は LightingScene）
//  ・RSM_INSTANCE_COUNT：表のインスタンス数（既定は SceneRayFlags.w）
// ============================================================================
// レイトレーシング版のシェーダー（SHADER_RAYTRACING）か、RSM_INSTANCE_COUNT を自分で定義した DXR のコンピュート
// シェーダー（RaytracingCS）だけで有効。ラスター版のコンパイルでは何も宣言しない。
#if defined(RP_RAY_SHADOW_MATERIALS) && (defined(SHADER_RAYTRACING) || defined(RSM_INSTANCE_COUNT))
#include "PhysicalGlass.hlsli"
#include "ClusterPrimitive.hlsli"
#include "../../source/rendering/dxrshadowmask.h"

#ifndef RSM_SCENE
#define RSM_SCENE LightingScene
#endif
#ifndef RSM_INSTANCE_COUNT
#define RSM_INSTANCE_COUNT ((uint)SceneRayFlags.w)
#endif

#define RAY_SHADOW_MODE_ALPHA_TEST 2u
#define RAY_SHADOW_MODE_TRANSMITTANCE 3u
#define RAY_SHADOW_EVALUATE_ALPHA_TEST 1u
#define RAY_SHADOW_EVALUATE_TRANSMITTANCE 2u

#if defined(GEOMETRY_GLASS_INCLUDED)
// GeometryGlass.hlsli が同じ表を宣言済み（modelshaderPS）
#define RSM_MESHES GlassMeshes
#define RSM_VERTICES GlassVertices
#define RSM_INDICES GlassIndices
#define RSM_TEXTURES GlassTextures
#else
// C++ の GlassMesh（448 バイト）と同じ並び。末尾のプロシージャルテクスチャの引数（208 バイト）は使わない
struct RayShadowMeshData
{
    float4x4 World, NormalToWorld;
    uint4 Layout; // 頂点ストライド, インデックスのビット幅（0 = なし）, 頂点の開始, インデックスの開始
    float4 BaseColor, Emission, Optical, Absorption, OpticalExtra;
    uint4 Flags; // 媒質 ID, テクスチャ有無, 三角形数, アセットのマテリアル
    uint4 NoiseBase[13];
};
StructuredBuffer<RayShadowMeshData> RayShadowMeshes : register(t0, space12);
ByteAddressBuffer RayShadowVertices[16384] : register(t1, space12);
ByteAddressBuffer RayShadowIndices[16384] : register(t0, space13);
Texture2D<float4> RayShadowTextures[16384] : register(t0, space14);
#define RSM_MESHES RayShadowMeshes
#define RSM_VERTICES RayShadowVertices
#define RSM_INDICES RayShadowIndices
#define RSM_TEXTURES RayShadowTextures
#endif

// 三角形ごとに一度だけ索引形式を判定する。16bit 索引は先頭が上位半ワードでも常に 2 ワードに収まる。
uint3 RayShadowTriangleIndices(uint instance, uint primitive, uint4 layout)
{
    const uint first = primitive * 3u;
    if (layout.y == 0u)
    {
        return first + uint3(0u, 1u, 2u);
    }
    if (layout.y == 16u)
    {
        const uint address = layout.w + first * 2u;
        const uint lo = RSM_INDICES[NonUniformResourceIndex(instance)].Load(address & ~3u);
        const uint hi = RSM_INDICES[NonUniformResourceIndex(instance)].Load((address & ~3u) + 4u);
        return (address & 2u) == 0u ? uint3(lo & 65535u, lo >> 16u, hi & 65535u)
                                    : uint3(lo >> 16u, hi & 65535u, hi >> 16u);
    }
    return RSM_INDICES[NonUniformResourceIndex(instance)].Load3((layout.w + first * 4u) & ~3u);
}

// ベーステクスチャ（RGBA）。影はシャドウマップ相当の解像度で足りるので、1024 texel 程度の mip を点サンプルする
// （サンプラーを使わないので、どのルートシグネチャでも同じコードで動く）
float4 RayShadowLoadTexture(uint instance, float2 uv)
{
    uint width, height, levels;
    RSM_TEXTURES[NonUniformResourceIndex(instance)].GetDimensions(0, width, height, levels);
    if (width == 0 || height == 0)
    {
        return 1.0f;
    }
    // Preserve the original unrounded extent/1024 ceiling, including NPOT views.
    // For a positive integer n, ceil(log2(n)) = firstbithigh(n-1)+1 (n > 1).
    const uint longest = max(width, height);
    const uint lod = longest <= 1024u ? 0u : (uint)firstbithigh(longest - 1u) - 9u;
    const uint mip = min(lod, max(levels, 1u) - 1u);
    const uint2 size = max(uint2(width, height) >> mip, uint2(1, 1));
    const float2 wrapped = uv - floor(uv);
    const uint2 texel = min((uint2)(wrapped * float2(size)), size - 1u);
    return RSM_TEXTURES[NonUniformResourceIndex(instance)].Load(int3(texel, mip));
}

// Match the original normal-length guards, including degenerate normals and transforms.
float RayShadowIncidence(uint instance, float3 objectNormal, float3 direction)
{
    if (dot(objectNormal, objectNormal) > 1e-12f)
    {
        const float3 worldNormal = mul(float4(objectNormal, 0.0f), RSM_MESHES[instance].NormalToWorld).xyz;
        const float lengthSquared = dot(worldNormal, worldNormal);
        if (lengthSquared > 1e-12f)
        {
            return dot(worldNormal * rsqrt(lengthSquared), direction);
        }
    }
    return 1.0f;
}

// 候補の三角形を評価する。true = 完全に遮る（コミットする）、false = 通す（transmittance に透過率を掛ける）
// direction：影レイの方向（受光面 → ライト）
// geometryIndex：候補の GeometryIndex（RT Clusters のクラスター内番号を元の三角形番号に戻すのに使う）
bool RayShadowEvaluateCandidate(uint instance, uint geometryIndex, uint primitive, float2 bary, float3 direction,
                                uint modes, inout float3 transmittance)
{
    if (instance >= RSM_INSTANCE_COUNT)
    {
        return false;
    }
    const float4 extra = RSM_MESHES[instance].OpticalExtra;
    const uint packed = (uint)round(max(extra.w, 0.0f));
    const uint mode = packed & 3u;
    const bool twoSided = (packed & 4u) != 0u;
    if (mode == RAY_SHADOW_MODE_ALPHA_TEST)
    {
        if ((modes & RAY_SHADOW_EVALUATE_ALPHA_TEST) == 0u)
        {
            return false;
        }
    }
    else if (mode == RAY_SHADOW_MODE_TRANSMITTANCE)
    {
        if ((modes & RAY_SHADOW_EVALUATE_TRANSMITTANCE) == 0u)
        {
            return false;
        }
    }
    else
    {
        // 想定外（マスク 0x08 は 2 / 3 だけに付く）：アルファテストを評価するレイでは不透明として扱う
        return (modes & RAY_SHADOW_EVALUATE_ALPHA_TEST) != 0u;
    }

    const uint4 layout = RSM_MESHES[instance].Layout;
    const uint4 flags = RSM_MESHES[instance].Flags;
    primitive = ResolveClusterPrimitive(RSM_INDICES[NonUniformResourceIndex(instance)], geometryIndex, primitive);
    if (primitive >= flags.z || layout.x < 12)
    {
        return false;
    }
    // アルファテストには法線は不要。テクスチャがなければ UV も使わない。
    const bool needNormal = mode == RAY_SHADOW_MODE_TRANSMITTANCE && layout.x >= 24;
    const bool needUv = flags.y != 0u && layout.x >= 32;
    const bool classifyBeforeTexture = needNormal && !twoSided && flags.y != 0u;
    float cosIncident = 1.0f;
    float2 uv = 0.0f;
    float3 objectNormal = 0.0f;
    [branch] if (needNormal || needUv)
    {
        const float3 weights = float3(1.0f - bary.x - bary.y, bary.x, bary.y);
        const uint3 offsets = layout.z + RayShadowTriangleIndices(instance, primitive, layout) * layout.x;
        if (needNormal)
        {
            [unroll] for (uint corner = 0; corner < 3; ++corner)
            {
                objectNormal += asfloat(RSM_VERTICES[NonUniformResourceIndex(instance)].Load3(offsets[corner] + 12)) *
                                weights[corner];
            }
        }
        // A closed sheet's rejected back face contributes nothing regardless of
        // its opacity. Use the interpolated shading normal, not triangle winding.
        [branch] if (classifyBeforeTexture)
        {
            cosIncident = RayShadowIncidence(instance, objectNormal, direction);
            if (cosIncident < 0.0f)
            {
                return false;
            }
        }
        if (needUv)
        {
            [unroll] for (uint corner = 0; corner < 3; ++corner)
            {
                uv += asfloat(RSM_VERTICES[NonUniformResourceIndex(instance)].Load2(offsets[corner] + 24)) *
                      weights[corner];
            }
        }
    }

    // 不透明度 = ベースカラーのアルファ（マテリアルの Alpha 込み）× テクスチャのアルファ（ShadowMapPS と同じ）
    float4 color = RSM_MESHES[instance].BaseColor;
    if (flags.y != 0u)
    {
        color *= RayShadowLoadTexture(instance, uv);
    }
    const float opacity = saturate(color.a);
    if (mode == RAY_SHADOW_MODE_ALPHA_TEST)
    {
        return opacity >= max(extra.z, 1.0f / 255.0f);
    }

    // ---- 透過率（ShadowTransmissionPS と同じ式：入射面 1 枚で、出口の界面も含めた板として扱う）
    if (opacity < 1.0f / 255.0f)
    {
        return false;
    }
    // For the remaining cases preserve the original opacity-before-incidence order.
    if (!classifyBeforeTexture)
    {
        cosIncident = RayShadowIncidence(instance, objectNormal, direction);
        if (!twoSided && cosIncident < 0.0f)
        {
            return false;
        }
    }
    const float4 optical = RSM_MESHES[instance].Optical;
    const float4 absorption = RSM_MESHES[instance].Absorption;
    transmittance *= GlassShadowTransmission(color.rgb, opacity, cosIncident, optical.x, optical.y, optical.w,
                                             absorption.xyz, absorption.w);
    return false;
}

// マテリアル対応の影レイ。戻り値は RGB の透過率（0 = 遮蔽）。hitDistance は遮蔽したヒットの距離（無ければ 65504）
//  mask：0x01（不透明）| 0x08（マテリアル）など。modes：RAY_SHADOW_EVALUATE_*
//  closest：true なら最も近い遮蔽を求める（デノイザーのヒット距離用）。false なら最初の遮蔽で打ち切る
float3 RayShadowTraceMaterial(RayDesc ray, uint mask, uint modes, bool closest, out float hitDistance)
{
    hitDistance = 65504.0f;
    float3 transmittance = 1.0f;
    RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(RSM_SCENE, closest ? RAY_FLAG_NONE : RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH, mask, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }
        if (RayShadowEvaluateCandidate(query.CandidateInstanceID(), query.CandidateGeometryIndex(),
                                       query.CandidatePrimitiveIndex(),
                                       query.CandidateTriangleBarycentrics(), ray.Direction, modes, transmittance))
        {
            query.CommitNonOpaqueTriangleHit();
        }
        else if (!closest && max(transmittance.x, max(transmittance.y, transmittance.z)) < 1.0f / 1024.0f)
        {
            // 半透明が重なってほぼ真っ黒：これ以上の走査は結果を変えない
            transmittance = 0.0f;
            query.Abort();
        }
    }
    if (query.CommittedStatus() != COMMITTED_NOTHING)
    {
        hitDistance = query.CommittedRayT();
        return 0.0f;
    }
    return transmittance;
}

#if defined(SHADER_RAYTRACING)
// SceneRayShadow.hlsli の宣言の定義（ライティングシェーダー用：LightingScene、マスク 0x01 | 0x08）
float3 RayShadowTraceColor(RayDesc ray, uint modes)
{
    float hitDistance;
    // 透過率だけを求めるとき（太陽の色付き透過率）は、透過率キャスターだけを走査する
    const uint mask = modes == RAY_SHADOW_EVALUATE_TRANSMITTANCE ? DxrShadowMask::Transmittance
                                                                 : (DxrShadowMask::Opaque | DxrShadowMask::Material);
    return RayShadowTraceMaterial(ray, mask, modes, false, hitDistance);
}
#endif

#endif // RP_RAY_SHADOW_MATERIALS
#endif
