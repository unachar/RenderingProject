#ifndef GEOMETRY_GLASS_INCLUDED
#define GEOMETRY_GLASS_INCLUDED
#ifdef SHADER_RAYTRACING
struct GlassMeshData
{
    float4x4 World, NormalToWorld;
    uint4 Layout;
    float4 BaseColor, Emission, Optical, Absorption, OpticalExtra;
    uint4 Flags;
    ProceduralTexture::Parameters NoiseBase;
};

StructuredBuffer<GlassMeshData> GlassMeshes : register(t0, space12);
ByteAddressBuffer GlassVertices[16384] : register(t1, space12);
ByteAddressBuffer GlassIndices[16384] : register(t0, space13);
Texture2D<float4> GlassTextures[16384] : register(t0, space14);
#include "GlassHitLighting.hlsli"
#include "ReflectionMedia.hlsli"
#include "ClusterPrimitive.hlsli"

uint GlassIndex(uint instance, uint index, GlassMeshData mesh)
{
    if (mesh.Layout.y == 0)
    {
        return index;
    }
    uint address = mesh.Layout.w + index * (mesh.Layout.y == 16 ? 2 : 4);
    uint word = GlassIndices[NonUniformResourceIndex(instance)].Load(address & ~3u);
    return mesh.Layout.y == 16 ? ((word >> ((address & 2u) * 8u)) & 65535u) : word;
}

struct GlassHit
{
    uint Instance;
    float Distance;
    float3 Position, Normal, Geometric;
    float2 UV;
    float3 Color;
    float Opacity;
};

bool TraceGlassBoundary(float3 origin, float3 direction, float coneAngle, float traveled, out GlassHit hit)
{
    hit = (GlassHit)0;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0.00001f;
    ray.TMax = 2000.0f;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x06, ray);
    while (query.Proceed())
    {
    }
    if (query.CommittedStatus() == COMMITTED_NOTHING)
    {
        return false;
    }
    uint instance = query.CommittedInstanceID();
    if (instance >= (uint)SceneRayFlags.w)
    {
        return false;
    }
    GlassMeshData mesh = GlassMeshes[instance];
    // RT Clusters のヒットは元の三角形番号に戻す（変換表はインデックスバッファのリソース先頭）
    uint primitive = ResolveClusterPrimitive(GlassIndices[NonUniformResourceIndex(instance)],
                                             query.CommittedGeometryIndex(), query.CommittedPrimitiveIndex());
    if (primitive >= mesh.Flags.z)
    {
        return false;
    }
    float2 bary = query.CommittedTriangleBarycentrics();
    float3 weights = float3(1 - bary.x - bary.y, bary);
    float3 positions[3];
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
    BuiltInTrianglePositions triPos = query.CommittedTriangleObjectPositions();
    positions[0] = mul(float4(triPos.p0, 1.0f), mesh.World).xyz;
    positions[1] = mul(float4(triPos.p1, 1.0f), mesh.World).xyz;
    positions[2] = mul(float4(triPos.p2, 1.0f), mesh.World).xyz;
#endif
    float2 triangleUV[3];
    float3 smoothNormal = 0;
    float2 uv = 0;
    float3 vertexColor = 0;
    [unroll] for (uint corner = 0; corner < 3; ++corner)
    {
        uint index = GlassIndex(instance, primitive * 3 + corner, mesh);
        uint offset = mesh.Layout.z + index * mesh.Layout.x;
#if !defined(USE_SM610_RT_POSITIONS) || (USE_SM610_RT_POSITIONS == 0)
        float3 p = asfloat(GlassVertices[NonUniformResourceIndex(instance)].Load3(offset));
        positions[corner] = mul(float4(p, 1), mesh.World).xyz;
#endif
        if (mesh.Layout.x >= 24)
        {
            smoothNormal +=
                asfloat(GlassVertices[NonUniformResourceIndex(instance)].Load3(offset + 12)) * weights[corner];
        }
        triangleUV[corner] =
            mesh.Layout.x >= 32 ? asfloat(GlassVertices[NonUniformResourceIndex(instance)].Load2(offset + 24)) : 0.0f;
        uv += triangleUV[corner] * weights[corner];
        if (mesh.Layout.x >= 44)
        {
            vertexColor +=
                asfloat(GlassVertices[NonUniformResourceIndex(instance)].Load3(offset + 32)) * weights[corner];
        }
    }
    float3 geometric =
        SafeNormalizeCommon(cross(positions[1] - positions[0], positions[2] - positions[0]), float3(0, 1, 0));
    smoothNormal = SafeNormalizeCommon(mul(float4(smoothNormal, 0), mesh.NormalToWorld).xyz, geometric);
    if (dot(geometric, smoothNormal) < 0)
    {
        geometric = -geometric;
    }
    hit.Instance = instance;
    hit.Distance = query.CommittedRayT();
    hit.Position = origin + direction * hit.Distance;
    hit.Normal = smoothNormal;
    hit.Geometric = geometric;
    hit.UV = uv;
    hit.Color = max(mesh.BaseColor.rgb, 0.0f);
    hit.Opacity = saturate(mesh.BaseColor.a);
    if (mesh.NoiseBase.Width != 0)
    {
        float2 footprint = 0;
        float2 d1 = triangleUV[1] - triangleUV[0], d2 = triangleUV[2] - triangleUV[0];
        float determinant = d1.x * d2.y - d1.y * d2.x;
        if (abs(determinant) > 1e-12f && all(ViewportSize > 0))
        {
            float3 e1 = positions[1] - positions[0], e2 = positions[2] - positions[0];
            float2 worldPerUv = float2(length((e1 * d2.y - e2 * d1.y) / determinant),
                                      length((e2 * d1.x - e1 * d2.x) / determinant));
            float rayWidth = max(hit.Distance, 0.01f) / min(ViewportSize.x, ViewportSize.y);
            footprint = rayWidth / max(worldPerUv, 1e-4f.xx);
        }
        hit.Color *= ProceduralTexture::CachedColorReadOnly(mesh.NoiseBase, uv, footprint);
    }
    // ラスターパスではアセットのマテリアルは白から始める。設定されたプリミティブやモデルの
    // 頂点 RGB を使うのは従来のマテリアルだけ。
    if ((mesh.Flags.w & 1u) == 0u && mesh.Layout.x >= 44)
    {
        hit.Color *= vertexColor;
    }
    if (mesh.Flags.y != 0)
    {
        uint width, height, levels;
        GlassTextures[NonUniformResourceIndex(instance)].GetDimensions(0, width, height, levels);
        float3 e1 = positions[1] - positions[0];
        float3 e2 = positions[2] - positions[0];
        float2 duv1 = triangleUV[1] - triangleUV[0];
        float2 duv2 = triangleUV[2] - triangleUV[0];
        float area = max(length(cross(e1, e2)), 1e-10f);
        float uvDensity = sqrt(abs(duv1.x * duv2.y - duv1.y * duv2.x) / area);
        float footprint = max(coneAngle * (traveled + hit.Distance), 1e-6f);
        float lod =
            clamp(log2(max(footprint * uvDensity * max(width, height), 1.0f)), 0.0f, (float)max(levels, 1u) - 1.0f);
        float4 texel = GlassTextures[NonUniformResourceIndex(instance)].SampleLevel(g_SamplerState, uv, lod);
        hit.Color *= texel.rgb;
        hit.Opacity *= saturate(texel.a);
    }
    return all(isfinite(hit.Position)) && all(isfinite(hit.Normal)) && all(isfinite(hit.Color));
}

float3 GlassHitRadiance(GlassHit hit, float3 direction, bool reflectedHit = false)
{
    GlassMeshData mesh = GlassMeshes[hit.Instance];
    float3 N = dot(hit.Normal, direction) < 0 ? hit.Normal : -hit.Normal;
    // 常に実際のヒットをシェーディングする。画面色の近道、可視性の
    // 切り替え、主マテリアルのグローバル値で床の色を変えない。
    float f0 = saturate(mesh.OpticalExtra.y);
    float3 direct = GlassEvaluateWorldDirect(hit.Position, N, -direction, hit.Color, mesh.Optical.w, mesh.Optical.z,
                                             f0, 1.0f, reflectedHit);
    return direct + max(mesh.Emission.rgb * mesh.Emission.w, 0.0f);
}

float GlassRayEpsilon(float3 p)
{
    return max(0.000005f, max(abs(p.x), max(abs(p.y), abs(p.z))) * 0.00000025f);
}

float3 TransparentRaySky(float3 direction, float roughness)
{
    // 太陽の鏡面ハイライトは直接光で積分済み。空の円盤を重複加算しない。
    if (SkyParameters.x > 0.5f)
        return EvaluatePhysicalSkyFast(direction, max(roughness * roughness, 0.001f), false);
    return SampleEnvironmentLatLong(direction, roughness);
}

// 反射は一次反射まで。反射先の透過面は薄板として扱い、背後の物体まで追跡する。
// firstDistance：最初に当たった面までの距離（空に抜けたら 1e30）。反射レイの霧に使う。
float3 TraceTransparentRadiance(float3 origin, float3 direction, float roughness, float cone, out float firstDistance)
{
    float3 radiance = 0;
    float3 throughput = 1;
    float traveled = 0;
    firstDistance = 1e30f;
    [loop] for (uint layer = 0; layer < 4; ++layer)
    {
        GlassHit hit;
        if (!TraceGlassBoundary(origin, direction, cone, traveled, hit))
            return radiance + throughput * TransparentRaySky(direction, roughness);
        if (layer == 0)
            firstDistance = hit.Distance;

        GlassMeshData mesh = GlassMeshes[hit.Instance];
        float transmission = saturate(mesh.Optical.y);
        float3 normal = dot(hit.Normal, direction) < 0 ? hit.Normal : -hit.Normal;
        float metallic = saturate(mesh.Optical.w);
        // A fully transmitting layer only attenuates the ray to the next hit.
        [branch] if (hit.Opacity > 0 && transmission < 1)
        {
            float3 indirect = SampleEnvironmentLatLong(normal, 1.0f) * hit.Color * (1 - metallic);
            float3 shaded = GlassHitRadiance(hit, direction, true) + indirect;
            radiance += throughput * hit.Opacity * (1 - transmission) * shaded;
        }
        if (hit.Opacity >= 0.999f && transmission <= 0.001f)
            return radiance;

        throughput *= GlassShadowTransmission(hit.Color, hit.Opacity, dot(normal, direction), mesh.Optical.x,
                                               transmission, metallic, mesh.Absorption.xyz, mesh.Absorption.w);
        if (max(throughput.x, max(throughput.y, throughput.z)) < 0.001f)
            return radiance;
        traveled += hit.Distance;
        origin = hit.Position + direction * max(GlassRayEpsilon(hit.Position), 0.0001f);
    }
    return radiance;
}

float3 TraceTransparentReflection(float3 position, float3 normal, float3 view, float roughness)
{
    float3 N = dot(normal, view) < 0 ? -normal : normal;
    float3 R = normalize(reflect(-view, N));
    float bias = max(GlassRayEpsilon(position), SceneRayParameters.y * 0.25f);
    float3 origin = position + N * bias;
    float alpha = roughness * roughness;
    float cone = max(alpha * 0.5f, 1.0f / max(ViewportSize.y, 1.0f));
    // 光沢面（α < 0.1 ≒ roughness < 0.32）では 3 本のずれは高々 0.1 rad で、空は粗さでぼかした値を返し、
    // 物体への命中も cone で広げて読むので 1 本でほぼ同じ見た目になる。波の法線でレイがばらけると
    // 1 本ごとの追跡が重くなる（水面全体で約 3 倍の負荷）ため、ばらつきが見える粗い面だけ 3 本にする。
    uint count = alpha < 0.1f ? 1u : 3u;
    // 反射レイの霧（ReflectionMedia.hlsli）。最初に当たった面（重なった薄板の手前）までの区間で代表する。
    const int sunIndex = CloudSunIndex();
    const float3 sunIrradiance =
        sunIndex >= 0 ? max(LightColors[sunIndex].rgb, 0.0f) * max(LightColors[sunIndex].a, 0.0f) : 0.0f;
    const float cameraDistance = length(position - CameraPos);
    float3 sum = 0;
    [loop] for (uint i = 0; i < count; ++i)
    {
        float3 rayDir = R;
        [branch] if (count > 1u)
        {
            float3 tangent = normalize(cross(abs(R.y) < 0.99f ? float3(0,1,0) : float3(1,0,0), R));
            float3 bitangent = cross(R, tangent);
            const float2 disk[3] = {float2(1, 0), float2(-0.5f, 0.8660254f), float2(-0.5f, -0.8660254f)};
            rayDir = normalize(R + alpha * (tangent * disk[i].x + bitangent * disk[i].y));
            if (dot(rayDir, N) <= 0) rayDir = R;
        }
        float firstDistance;
        float3 radiance = TraceTransparentRadiance(origin, rayDir, roughness, cone, firstDistance);
        // Reconverge sky and geometry rays before the shared fog and sky samples.
        const bool sky = firstDistance >= 1e29f;
        [branch] if (!sky)
            radiance = ApplyReflectionAerialPerspective(origin, rayDir, firstDistance, radiance);
        float fogDistance = sky ? ReflectionSkyFogDistance(cameraDistance) : firstDistance;
        radiance = ApplyReflectionHeightFog(origin, rayDir, fogDistance, sunIrradiance, radiance, cameraDistance);
        float skyRange = HeightFogParams4.y > 0.0f ? HeightFogParams4.z : 100.0f;
        sum += ApplyReflectionAtmosphereMedium(origin, rayDir, sky ? skyRange : firstDistance,
                                               cameraDistance, sunIrradiance, radiance, sky);
    }
    return sum / count;
}

// 外向きに閉じたメッシュが必要。透過経路は決定的に計算する。
// 表面の反射はラスタ面で一度だけ評価し、全反射は実際の形状をたどる。
// 透過ラフネスのローブ。透過方向を中心に、接平面上の lobe（単位円内）× spread だけ傾ける。
// spread は GGX の α（= roughness²）に比例させる。裏側（入射側）へ出る場合は元の方向を使う。
float3 GlassRoughTransmit(float3 transmitted, float3 Ng, float roughness, float2 lobe)
{
    if (roughness <= 0.001f || dot(lobe, lobe) <= 1e-8f)
    {
        return transmitted;
    }
    float3 t = normalize(transmitted);
    float3 up = abs(t.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 tx = normalize(cross(up, t));
    float3 ty = cross(t, tx);
    float spread = roughness * roughness * 0.75f;
    float3 jittered = normalize(t + (tx * lobe.x + ty * lobe.y) * spread);
    return dot(jittered, Ng) < 0.0f ? jittered : t;
}

bool IntegrateGeometryGlass(GlassHit hit, float3 origin, float3 direction, float coneAngle, float2 lobe,
                            SurfaceData primary, bool useGraph, out float3 radiance)
{
    radiance = 0;
    float traveled = 0;
    uint mediumID[8];
    float mediumIOR[8];
    float3 mediumSigma[8];
    [unroll] for (uint z = 0; z < 8; ++z)
    {
        mediumID[z] = 0;
        mediumIOR[z] = 1;
        mediumSigma[z] = 0;
    }
    uint count = 0;
    float3 throughput = 1;
    float pathRoughness = 0;
    [loop] for (uint boundary = 0; boundary < 24; ++boundary)
    {
        GlassMeshData mesh = GlassMeshes[hit.Instance];
        // ラスタ面と一致した最初の境界だけにグラフの出力を適用。奥の別の物体には引き継がない。
        if (boundary == 0 && useGraph)
        {
            mesh.Optical = float4(primary.IOR, primary.Transmission, primary.Roughness, primary.Metallic);
            mesh.Emission = float4(primary.Emissive, 1.0f);
            hit.Color = primary.BaseColor;
            hit.Normal = dot(primary.NormalWS, hit.Geometric) < 0.0f ? -primary.NormalWS : primary.NormalWS;
        }
        bool dielectric = mesh.Optical.y > 0.001f && mesh.Optical.w < 0.999f;
        bool entering = dot(direction, hit.Geometric) < 0;
        if (dielectric)
        {
            pathRoughness = max(pathRoughness, saturate(mesh.OpticalExtra.x));
        }
        if (boundary == 0 && dielectric && !entering)
        {
            mediumID[0] = mesh.Flags.x;
            mediumIOR[0] = max(mesh.Optical.x, 1.0f);
            mediumSigma[0] =
                max(mesh.Absorption.xyz, 0) - log(clamp(hit.Color, 1e-4f, 1)) / max(mesh.Absorption.w, 1e-4f);
            count = 1;
        }
        if (count > 0)
        {
            throughput *= exp(-min(mediumSigma[count - 1] * hit.Distance, 80.0f));
        }
        if (max(throughput.x, max(throughput.y, throughput.z)) < 0.0001f)
        {
            return true;
        }
        if (!dielectric)
        {
            radiance += throughput * GlassHitRadiance(hit, direction);
            return true;
        }
        float etaI = count > 0 ? mediumIOR[max((int)count - 1, 0)] : 1.0f;
        int found = -1;
        [unroll] for (uint k = 0; k < 8; ++k)
        {
            if (k < count && mediumID[k] == mesh.Flags.x)
            {
                found = (int)k;
            }
        }
        float etaT;
        if (entering)
        {
            etaT = max(mesh.Optical.x, 1.0f);
        }
        else if (found >= 0)
        {
            etaT = etaI;
            if ((uint)found == count - 1)
            {
                etaT = 1.0f;
                if (count > 1)
                {
                    etaT = mediumIOR[max((int)count - 2, 0)];
                }
            }
        }
        else
        {
            etaI = max(mesh.Optical.x, 1.0f);
            etaT = count > 0 ? mediumIOR[max((int)count - 1, 0)] : 1.0f;
        }
        float3 N = entering ? hit.Normal : -hit.Normal;
        float3 Ng = entering ? hit.Geometric : -hit.Geometric;
        if (dot(N, direction) >= -0.00001f)
        {
            N = Ng;
        }
        float3 transmitted = refract(direction, N, etaI / max(etaT, 1e-6f));
        if (dot(transmitted, transmitted) > 1e-8f && dot(transmitted, Ng) >= 0)
        {
            N = Ng;
            transmitted = refract(direction, N, etaI / max(etaT, 1e-6f));
        }
        bool tir = dot(transmitted, transmitted) < 1e-8f;
        float F = GlassFresnel(-dot(direction, N), etaI, etaT);
        if (entering || boundary == 0)
        {
            float transmission = saturate(mesh.Optical.y);
            float metallic = saturate(mesh.Optical.w);
            float f0 = pow((etaI - etaT) / max(etaI + etaT, 1e-6f), 2);
            float3 direct = GlassEvaluateWorldDirect(hit.Position, N, -direction, hit.Color, metallic, mesh.Optical.z,
                                                     f0, 1 - transmission);
            radiance += throughput * (direct + mesh.Emission.rgb * mesh.Emission.w);
        }
        if (tir)
        {
            float3 reflected = reflect(direction, N);
            if (dot(reflected, Ng) <= 0)
            {
                reflected = reflect(direction, Ng);
            }
            direction = normalize(reflected);
        }
        else
        {
            // 透過経路には反射分を残さない。
            throughput *= 1 - F;
            if (entering)
            {
                if (count >= 8)
                {
                    return true;
                }
                mediumID[count] = mesh.Flags.x;
                mediumIOR[count] = etaT;
                mediumSigma[count] =
                    max(mesh.Absorption.xyz, 0) - log(clamp(hit.Color, 1e-4f, 1)) / max(mesh.Absorption.w, 1e-4f);
                ++count;
                throughput *= saturate(mesh.Optical.y) * (1 - saturate(mesh.Optical.w));
            }
            else if (found >= 0)
            {
                [unroll] for (uint m = 0; m < 7; ++m)
                {
                    if (m >= (uint)found && m + 1 < count)
                    {
                        mediumID[m] = mediumID[m + 1];
                        mediumIOR[m] = mediumIOR[m + 1];
                        mediumSigma[m] = mediumSigma[m + 1];
                    }
                }
                --count;
            }
            // 透過ラフネス：界面ごとに、その界面のラフネスで透過方向を広げる
            direction = GlassRoughTransmit(normalize(transmitted), Ng, saturate(mesh.OpticalExtra.x), lobe);
        }
        traveled += hit.Distance;
        // 各界面を通じてテクスチャの投影範囲を連続させる。
        // 粗さはフィルタリングに影響し、スネルの法則による方向自体は変えない。
        // ローブの広がり（サンプル間隔）分だけテクスチャもぼかし、サンプル数が少なくても段差を目立たせない。
        coneAngle = max(coneAngle, pathRoughness * pathRoughness * 0.25f);
        float epsilon = GlassRayEpsilon(hit.Position);
        origin = hit.Position + Ng * (tir ? epsilon : -epsilon) + direction * (epsilon * 0.25f);
        if (count > 0)
        {
            throughput *= exp(-min(mediumSigma[count - 1] * epsilon, 80.0f));
        }
        if (!TraceGlassBoundary(origin, direction, coneAngle, traveled, hit))
        {
            if (count == 0)
            {
                radiance += throughput * TransparentRaySky(direction, pathRoughness);
            }
            return true;
        }
    }
    return true; // 界面数に上限を設け、減衰していない背景が漏れるのを防ぐ
}

// 固定のサブピクセルサンプルを使い、フレームごとのランダムなジッターや古い履歴は使わない。
// 低い内部解像度では 4 経路、大きな描画先では 1 経路を維持する。
bool TraceGeometryGlass(float3 rasterPosition, float3 viewDir, float3 rayDx, float3 rayDy,
                        float3 originDx, float3 originDy, SurfaceData primary, bool useGraph, out float3 radiance,
                        out bool ownsPixel)
{
    radiance = 0;
    ownsPixel = true;
    if (QualityFlags.w < 0.5f || SceneRayFlags.z < 0.5f || SceneRayFlags.w < 0.5f)
    {
        return false;
    }
    float3 direction = -viewDir;
    float3 origin = SurfaceCameraOriginCommon(rasterPosition, CameraPos);
    float rasterDistance = length(rasterPosition - origin);
    float coneAngle = max(max(length(rayDx), length(rayDy)),
                          max(length(originDx), length(originDy)) / max(rasterDistance, 0.001f));
    coneAngle = max(coneAngle, 1e-6f);
    GlassHit center;
    if (!TraceGlassBoundary(origin, direction, coneAngle, 0.0f, center))
    {
        return false;
    }
    GlassMeshData first = GlassMeshes[center.Instance];
    if (first.Optical.y <= 0.001f)
    {
        return false;
    }
    // 固定のワールド空間しきい値の代わりに、ピクセルの投影範囲の小さな割合を使い、
    // 曲面メッシュで RT とフォールバックの担当が交互に変わるのを防ぐ。
    float tolerance = max(0.0001f, rasterDistance * coneAngle * 0.05f);
    if (center.Distance < rasterDistance - tolerance)
    {
        ownsPixel = false;
        return true;
    }
    if (abs(center.Distance - rasterDistance) > tolerance)
    {
        return false;
    }
    uint width, height;
    SceneColorTexture.GetDimensions(width, height);
    float roughness = saturate(first.OpticalExtra.x);
    bool rough = roughness > 0.01f;
    // 透過ラフネスがあるときはローブを 8 方向（ラフネスが小さいときは 4）で積分する。
    // パターンは画素位置で回転させるだけで、フレーム間では固定（履歴に依存しない）。
    uint sampleCount = rough ? (roughness > 0.25f ? 8u : 4u) : (width < 960u ? 4u : 1u);
    float rotation = 0.0f;
    if (rough)
    {
        float2 screenUv;
        ProjectWorldToScreenCommon(rasterPosition, screenUv);
        float2 pixel = floor(screenUv * float2(max(width, 1u), max(height, 1u)));
        rotation = 6.2831853f * frac(52.9829189f * frac(dot(pixel, float2(0.06711056f, 0.00583715f))));
    }
    const float2 offsets[3] = {float2(-0.28f, -0.16f), float2(0.28f, -0.16f), float2(0.0f, 0.32f)};
    float3 centerRadiance = 0;
    radiance = 0;
    [loop] for (uint sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
    {
        float2 lobe = 0;
        if (rough)
        {
            // Vogel の円盤配置（黄金角）。単位円内に均等に並ぶ。
            float r = sqrt((sampleIndex + 0.5f) / sampleCount);
            float theta = sampleIndex * 2.3999632f + rotation;
            lobe = float2(cos(theta), sin(theta)) * r;
        }
        if (sampleIndex == 0)
        {
            IntegrateGeometryGlass(center, origin, direction, coneAngle, lobe, primary, useGraph, centerRadiance);
            radiance += centerRadiance;
            continue;
        }
        float2 offset = sampleIndex <= 3u ? offsets[sampleIndex - 1] : 0.0f;
        float3 sampleDirection = SafeNormalizeCommon(direction + rayDx * offset.x + rayDy * offset.y, direction);
        float3 sampleOrigin = origin + originDx * offset.x + originDy * offset.y;
        GlassHit sampleHit = center;
        float3 sampleRadiance = centerRadiance;
        bool sameGlass = all(offset == 0.0f);
        if (!sameGlass && TraceGlassBoundary(sampleOrigin, sampleDirection, coneAngle, 0.0f, sampleHit))
        {
            GlassMeshData sampleMesh = GlassMeshes[sampleHit.Instance];
            // 隣接する不透明な物体をガラスの輪郭へにじませない。
            sameGlass = sampleMesh.Optical.y > 0.001f && sampleMesh.Flags.x == first.Flags.x;
        }
        if (sameGlass)
        {
            // サブピクセルのずらしが無いサンプル（5 本目以降）は中心のヒットをローブだけ変えて再利用する
            IntegrateGeometryGlass(sampleHit, sampleOrigin, sampleDirection, coneAngle, lobe, primary, useGraph, sampleRadiance);
        }
        radiance += sampleRadiance;
    }
    radiance /= sampleCount;
    return true;
}
#endif
#endif

