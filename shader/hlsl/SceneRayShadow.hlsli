#ifndef SCENE_RAY_SHADOW_HLSLI
#define SCENE_RAY_SHADOW_HLSLI

#if defined(SHADER_RAYTRACING) || defined(SHADER_MATERIAL_OPTICS_PREVIEW)
cbuffer SceneRayGlobals : register(b5)
{
    float4 SceneRayFlags;      // DXR 影、影方式 (0: ラスタ、1: DXR)、TLAS 準備、ガラスの件数
    // 最大範囲、法線バイアス、角半径、負の影サンプル数（正はマテリアルプレビュー専用）。
    float4 SceneRayParameters;
    uint4 SceneShadowLights[160];
    // x = マテリアル対応の影レイが有効（アルファテスト / 透過率のキャスターを影レイで評価する）
    // y = 透過率のキャスターがある（太陽のデノイズ済み可視性に、色付きの透過率を掛ける）
    float4 SceneRayMaterialFlags;
};
#endif

#ifdef SHADER_RAYTRACING
RaytracingAccelerationStructure LightingScene : register(t25);

#if defined(RP_RAY_SHADOW_MATERIALS)
// RayShadowMaterial.hlsli で定義する（このシェーダーはマテリアルの表をバインドしている）。
// modes：bit0 = アルファテストで遮る、bit1 = 透過率を掛ける。戻り値は RGB の透過率（0 = 完全に遮蔽）。
float3 RayShadowTraceColor(RayDesc ray, uint modes);
#endif

// 影レイ 1 本（RGB の透過率）。マテリアル対応が無効なら、従来どおり不透明のキャスターだけを判定する。
float3 TraceSceneShadowRayColor(RayDesc ray)
{
#if defined(RP_RAY_SHADOW_MATERIALS)
    [branch] if (SceneRayMaterialFlags.x > 0.5f)
    {
        return RayShadowTraceColor(ray, 3u);
    }
#endif
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x01, ray);
    while (query.Proceed())
    {
    }
    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0f : 0.0f;
}

// RGB の透過率をスカラーの可視性にする（スカラーしか扱えない呼び出し元用：輝度の重み）
float SceneShadowScalar(float3 transmittance)
{
    return saturate(dot(transmittance, float3(0.2126f, 0.7152f, 0.0722f)));
}

RayDesc MakeSceneShadowRay(float3 position, float3 normal, float3 lightDirection, float maximumDistance)
{
    RayDesc ray;
    float3 offsetDirection = dot(normal, normal) > 0.01f ? normal : lightDirection;
    ray.Origin = position + offsetDirection * SceneRayParameters.y;
    ray.Direction = lightDirection;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = max(maximumDistance - SceneRayParameters.y, ray.TMin + 0.001f);
    return ray;
}

float3 TraceSceneShadowColor(float3 position, float3 normal, float3 lightDirection, float maximumDistance)
{
    if (SceneRayFlags.y < 0.5f || SceneRayFlags.z < 0.5f)
    {
        return 1.0f;
    }
    return TraceSceneShadowRayColor(MakeSceneShadowRay(position, normal, lightDirection, maximumDistance));
}

float TraceSceneShadow(float3 position, float3 normal, float3 lightDirection, float maximumDistance)
{
    return SceneShadowScalar(TraceSceneShadowColor(position, normal, lightDirection, maximumDistance));
}

// 太陽：デノイズ済みの可視性（RaytracingCS：不透明 + アルファテスト）に掛ける、半透明キャスターの色付き透過率。
// 透過率のキャスターだけ（マスク 0x08、modes = 透過率のみ）を太陽の中心方向へ 1 本で評価する。
float3 TraceSceneSunTransmittance(float3 position, float3 normal, float3 lightDirection)
{
#if defined(RP_RAY_SHADOW_MATERIALS)
    [branch] if (SceneRayMaterialFlags.y > 0.5f && SceneRayFlags.z > 0.5f)
    {
        return RayShadowTraceColor(MakeSceneShadowRay(position, normal, lightDirection, SceneRayParameters.x), 2u);
    }
#endif
    return 1.0f;
}

float3 TraceSceneDirectionalShadowColor(float3 position, float3 normal, float3 direction)
{
    const float radius = SceneRayParameters.z;
    const uint sampleCount = (uint)clamp(-SceneRayParameters.w, 1.0f, 8.0f);
    if (radius <= 0.0f || sampleCount == 1u)
    {
        return TraceSceneShadowColor(position, normal, direction, SceneRayParameters.x);
    }

    const float3 up = abs(direction.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 tangent = normalize(cross(up, direction));
    const float3 bitangent = cross(direction, tangent);
    float3 visibility = 0.0f;
    [loop] for (uint sample = 0; sample < sampleCount; ++sample)
    {
        const float angle = sample * 2.39996323f;
        const float distanceFromCenter = radius * sqrt((sample + 0.5f) / sampleCount);
        const float3 rayDirection = normalize(direction + distanceFromCenter *
            (cos(angle) * tangent + sin(angle) * bitangent));
        visibility += TraceSceneShadowColor(position, normal, rayDirection, SceneRayParameters.x);
    }
    return visibility / sampleCount;
}

float TraceSceneDirectionalShadow(float3 position, float3 normal, float3 direction)
{
    return SceneShadowScalar(TraceSceneDirectionalShadowColor(position, normal, direction));
}

float3 TraceSceneLocalShadowColor(float3 position, float3 normal, float3 lightDirection, float3 lightPosition,
                                  float sourceRadius)
{
    const float3 toLight = lightPosition - position;
    const float distanceToLight = length(toLight);
    if (sourceRadius <= 0.0f || distanceToLight <= 0.0001f)
    {
        return TraceSceneShadowColor(position, normal, lightDirection, min(distanceToLight, SceneRayParameters.x));
    }

    const float3 direction = toLight / distanceToLight;
    const float3 up = abs(direction.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0);
    const float3 tangent = normalize(cross(up, direction));
    const float3 bitangent = cross(direction, tangent);
    const uint sampleCount = 8u;
    float3 visibility = 0.0f;
    [loop] for (uint sample = 0; sample < sampleCount; ++sample)
    {
        const float angle = sample * 2.39996323f;
        const float radius = sourceRadius * sqrt((sample + 0.5f) / sampleCount);
        const float3 ray = toLight + radius * (cos(angle) * tangent + sin(angle) * bitangent);
        const float distanceToSample = length(ray);
        visibility += TraceSceneShadowColor(position, normal, ray / distanceToSample,
                                            min(distanceToSample, SceneRayParameters.x));
    }
    return visibility / sampleCount;
}

float TraceSceneLocalShadow(float3 position, float3 normal, float3 lightDirection, float3 lightPosition,
                            float sourceRadius)
{
    return SceneShadowScalar(TraceSceneLocalShadowColor(position, normal, lightDirection, lightPosition, sourceRadius));
}

// 始点（面上の点）から終点（ライト上の点）までの影レイ。MegaLights のリファレンス・M2 と同じ式
// （MegaLightsSampleCS.hlsl の MLTraceSegment と一致させる）
float TraceSceneSegment(float3 position, float3 normal, float3 target)
{
    if (SceneRayFlags.z < 0.5f)
    {
        return 1.0f;
    }
    const float bias = clamp(SceneRayParameters.y, 0.001f, 0.1f);
    const float3 origin = position + normal * bias;
    const float3 segment = target - origin;
    const float distance = length(segment);
    if (distance <= bias * 2.0f)
    {
        return 1.0f;
    }
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = segment / distance;
    ray.TMin = bias * 0.25f;
    ray.TMax = max(distance - bias, ray.TMin + 0.001f);
    // M2 の MegaLightsSampleCS（不透明のみ）と結果を揃えるため、ここも不透明のキャスターだけを判定する
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE> query;
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x01, ray);
    while (query.Proceed())
    {
    }
    return query.CommittedStatus() == COMMITTED_NOTHING ? 1.0f : 0.0f;
}
#endif

#endif
