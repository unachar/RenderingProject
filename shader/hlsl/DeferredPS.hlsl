#ifndef GEOMETRIC_SPECULAR_AA
#define GEOMETRIC_SPECULAR_AA 0
#endif
#define SHADER_3D
#ifndef SHADER_VISIBILITY_RESOLVE
#define POM_PIXEL_DEPTH_OUTPUT
#endif
#include "common.hlsl"

#ifdef SHADER_GPU_DRIVEN
#include "GPUDrivenOpaque.hlsli"
#else
Texture2D g_Texture : register(t0);
Texture2D g_NormalTexture : register(t2);
#endif
SamplerState g_SamplerState : register(s0);

#include "MaterialSurface.hlsli"
#include "NormalMapDecode.hlsli"
#include "ToonLighting.hlsli"
#include "LiveToonMaterial.hlsli"
#if !defined(SHADER_VISIBILITY_RESOLVE) || defined(SHADER_DISPLAY_MATERIAL_DETAIL)
#if defined(SHADER_GPU_DRIVEN) && !defined(SHADER_VISIBILITY_RESOLVE)
// ラスターの画素シェーダー：超解像のリアルタイム勾配を 2x2 クアッドで分担して評価する
#define DISPLACEMENT_REALTIME_QUAD_SHARING 1
#endif
#include "DisplacementHeight.hlsli"
#include "DisplacementDetail.hlsli"
#endif
#if GEOMETRIC_SPECULAR_AA
#include "GeometricSpecularAA.hlsli"
#endif

#if defined(SHADER_GPU_DRIVEN)
#if defined(MESHLET_DEBUG) || defined(NATIVE_GEOMETRY_DEBUG)
cbuffer GeometryVisualization : register(b6)
{
    uint GeometryDebugView;
    float GeometryAnimationTime; // Nanite のメッシュシェーダーと同じ時刻（ディスプレイスメントのスクロール）
}
#endif

GBufferOutput DebugGeometryGBuffer(PSInput3D input, float3 color)
{
    GBufferOutput output = (GBufferOutput)0;
    output.Color = float4(color, 1);
    output.Normal = MakeGBufferNormal(normalize(input.Normal));
    output.Depth = saturate(input.Position.z);
    output.EmissionAO.a = 1;
    return output;
}
#endif

#if defined(SHADER_GPU_DRIVEN) && (!defined(SHADER_VISIBILITY_RESOLVE) || defined(SHADER_DISPLAY_MATERIAL_DETAIL))
// ディスプレイスメントの法線（GBuffer）。メッシュシェーダーは位置だけを動かし、法線は元の面の向きのまま渡す。
// ここで高さマップの勾配から、ピクセルごとに凹凸の法線を作る（Mikkelsen の surface gradient。接線不要）。
//  ・dP/dx・dP/dy の法線方向成分は外積で消えるので、変位後の WorldPos の微分をそのまま使える
//  ・テッセレーションが粗い遠景でも、テクスチャの解像度ぶんの陰影が出る
// 近接の細部の遮蔽（チャンク Plane）。ApplySceneDisplacementNormal が求め、ShadeGBuffer が GBuffer へ書く。
//  g_DisplacementCavity：マイクロキャビティの AO（EmissionAO.a に掛ける）
//  g_DisplacementSelfShadow：高さマップのセルフシャドウの可視率（主光源。POM のセルフシャドウと同じ GBuffer の枠に書く）
//  g_DisplacementRayLift：影 / AO / 反射レイの始点を、面から高さ場の点まで視線上で持ち上げる距離（GBuffer 法線の a）
static float g_DisplacementCavity = 1.0f;
static float g_DisplacementSelfShadow = 1.0f;
static float g_DisplacementRayLift = 0.0f;

float3 ApplySceneDisplacementNormal(uint materialID, uint instanceID, float3 normal, float3 dpdx, float3 dpdy,
                                    float2 uv, float2 duvdx, float2 duvdy, float3 worldPos, float3 cameraPos,
                                    bool useTerrainDetail = true, bool helperLane = false)
{
    g_DisplacementCavity = 1.0f;
    g_DisplacementSelfShadow = 1.0f;
    g_DisplacementRayLift = 0.0f;
    const float4 displacement = LoadSceneDisplacement(gSceneMaterials, materialID);
    if (displacement.x < 0 || displacement.x >= 512 || displacement.y == 0)
    {
        return normal;
    }
#ifdef NATIVE_GEOMETRY_DEBUG
    const float time = GeometryAnimationTime;
#elif defined(SHADER_DISPLAY_MATERIAL_DETAIL)
    const float time = ConstantPadding; // 表示解像度パスの変位スクロール時刻
#else
    const float time = 0;
#endif
    const GPUInstanceData sceneInstance = gSceneInstances[instanceID];
    const bool isChunkPlane = (sceneInstance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u;
    const bool isFlatPlane =
        sceneInstance.LocalExtents.y <= 1e-4f && sceneInstance.LocalExtents.x > 0.0f && sceneInstance.LocalExtents.z > 0.0f;
    const bool isPlane = isChunkPlane || isFlatPlane;

    // 実行時に調整できる値（TerrainDetailSettings。b5 のルート定数）
    DisplacementDetailParams config;
    config.Flags = DetailFlags | 1u;
    config.Fbm = DetailFbm;
    config.Gully = DetailGully;
    config.Tiled = DetailTiled;
    config.TiledScale = DetailTiledScale;
    config.Cavity = DetailCavity;
    config.ShadowSteps = DetailShadowSteps;
    config.ShadowStrength = DetailShadowStrength;
    config.DistanceScale = DetailDistanceScale;

    float2 uvOffset = frac(displacement.zw * time);
    if (useTerrainDetail && isChunkPlane)
    {
        uvOffset += GpuInstanceChunkUvOffset(sceneInstance);
    }
    const float2 heightUv = uv + uvOffset;

    Texture2D heightMap = LoadMaterialTexture((uint)displacement.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    float rawLod = 0.0f;
    const float detailLod = ComputeDisplacementDetailLod(footprintX, footprintY, rawLod);
    const float displayDetailLod = DisplacementDisplayDetailLod(detailLod, config);
    const float displayRawLod = DisplacementDisplayDetailLod(rawLod, config);
    const float realtimeLod = DisplacementRealtimeLod(displayDetailLod, displayRawLod);
    const float fineLod = clamp(rawLod, 0.0f, maxLod);

    float mean = 0.5f;
    DisplacementHexState centerState = (DisplacementHexState)0;
    if (useTerrainDetail && isChunkPlane)
    {
        mean = heightMap.SampleLevel(g_SamplerState, float2(0.5f, 0.5f), maxLod).r;
        centerState = DisplacementEvaluateHex(heightUv);
    }

    // 超解像のリアルタイム計算は Plane / 非 Plane 共用で 1 か所だけ評価し、
    // VM インタープリターの多重展開によるシェーダー肥大化とレジスタ圧迫を防ぐ。
    float realtimeWeight = 0.0f;
    float2 realtimeGradient = float2(0.0f, 0.0f);
#ifdef DISPLACEMENT_REALTIME_DETAIL
    if (useTerrainDetail)
    {
        const uint realtimeProgram = LoadSceneRealtimeDetailProgram(gSceneMaterials, materialID);
        realtimeWeight = DisplacementRealtimeWeight(realtimeLod, 0.0f, true, realtimeProgram);
        bool runRealtime = realtimeWeight > 0.0f;
        bool quadShared = false;
#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
        // クアッドの 4 レーン（ヘルパーレーンを含む）で揃って評価し、隣の画素の高さとの差分で勾配を求める
        quadShared = true;
        runRealtime = DisplacementQuadAny(runRealtime);
#endif
        [branch] if (runRealtime)
        {
            // 表示画素のフットプリント（急斜面での過剰縮小を長軸 -1 ミップまでに制限）で差分と帯域制限を行う。
            const float pixelUv = max(0.5f * exp2(realtimeLod) / max(size.x, size.y), 1e-6f);
            realtimeGradient = DisplacementRealtimeGradient(realtimeProgram, heightUv, centerState, pixelUv,
                                                            g_SamplerState, (config.Flags & 8u) != 0u, isChunkPlane,
                                                            quadShared);
        }
    }
#endif
    // ヘルパーレーンはクアッドのリアルタイム勾配に高さを渡すためだけに来ている。残りの重い評価は省く
    if (helperLane)
    {
        return normal;
    }

    if (useTerrainDetail && isPlane)
    {
        // チャンク / 非チャンク Plane 共用：頂点で表せない細部をピクセルの Catmull-Rom・超解像で補う。
        const float4 detail0 = float4(displacement.x, displacement.y, uvOffset);
        const float4 detail1 = float4(2.0f * sceneInstance.LocalExtents.x, 2.0f * sceneInstance.LocalExtents.z, 1.0f, 0.0f);
        float2 occlusion = float2(1.0f, 1.0f);
        float centerHeight = 0.0f;
        bool hasCenterHeight = false;
#ifdef POM_HAS_MAIN_LIGHT
        const float3 planeNormal = EvaluateDisplacementPlaneSurfacePrepared(
            heightMap, size, maxLod, rawLod, detailLod, displayDetailLod, fineLod, mean, centerState, normal, heightUv,
            g_SamplerState, detail0, detail1, sceneInstance.World, PomMainLightDirection(worldPos), true, config,
            realtimeWeight, realtimeGradient, occlusion, centerHeight, hasCenterHeight, isChunkPlane);
#else
        const float3 planeNormal = EvaluateDisplacementPlaneSurfacePrepared(
            heightMap, size, maxLod, rawLod, detailLod, displayDetailLod, fineLod, mean, centerState, normal, heightUv,
            g_SamplerState, detail0, detail1, sceneInstance.World, float3(0.0f, 1.0f, 0.0f), false, config,
            realtimeWeight, realtimeGradient, occlusion, centerHeight, hasCenterHeight, isChunkPlane);
#endif
        g_DisplacementCavity = occlusion.x;
        g_DisplacementSelfShadow = occlusion.y;
        float localBaseHeight = sceneInstance.LocalCenter.y;
        if (isChunkPlane)
        {
            localBaseHeight = 0.0f;
        }
        g_DisplacementRayLift = DisplacementPlaneRayLiftPrepared(
            heightMap, fineLod, mean, centerState, heightUv, g_SamplerState, detail0, sceneInstance.World, worldPos,
            cameraPos, centerHeight, hasCenterHeight, isChunkPlane, localBaseHeight);
        return planeNormal;
    }

    const float2 texel = exp2(fineLod) / size;
    float2 heightGradient = float2(0.0f, 0.0f);
    if (useTerrainDetail)
    {
        if (realtimeWeight >= 1.0f)
        {
            heightGradient = realtimeGradient;
        }
        else
        {
            const bool cubic = realtimeLod < 0.5f;
            float deltaScale = 1.0f;
            if (cubic)
            {
                deltaScale = lerp(0.5f, 1.0f, saturate(fineLod));
            }
            const float2 fineDelta = texel * deltaScale;
            const float2 mipSize = max(floor(size / exp2(floor(fineLod))), float2(1.0f, 1.0f));
            heightGradient = DisplacementHeightGradientSized(heightMap, g_SamplerState, heightUv, fineDelta, fineLod,
                                                             false, 0.5f, cubic, mipSize);
            if (realtimeWeight > 0.0f)
            {
                heightGradient = lerp(heightGradient, realtimeGradient, realtimeWeight);
            }
            heightGradient += DisplacementSuperResolution(heightMap, g_SamplerState, heightUv, size, heightGradient,
                                                          true, false, 0.5f, rawLod, detailLod, 0.0f, maxLod, 0.0f,
                                                          config) *
                              (1.0f - realtimeWeight);
        }
    }
    else
    {
        const float hu0 = heightMap.SampleLevel(g_SamplerState, heightUv - float2(texel.x, 0), fineLod).r;
        const float hu1 = heightMap.SampleLevel(g_SamplerState, heightUv + float2(texel.x, 0), fineLod).r;
        const float hv0 = heightMap.SampleLevel(g_SamplerState, heightUv - float2(0, texel.y), fineLod).r;
        const float hv1 = heightMap.SampleLevel(g_SamplerState, heightUv + float2(0, texel.y), fineLod).r;
        heightGradient = float2(hu1 - hu0, hv1 - hv0) / (2.0f * texel);
    }
    // 高さはオブジェクト空間の長さ。ワールドの拡大率（体積の 3 乗根）で近似して合わせる
    const float3x3 world = (float3x3)gSceneInstances[instanceID].World;
    const float worldScale = pow(max(abs(determinant(world)), 1e-12f), 1.0f / 3.0f);
    const float scale = displacement.y * worldScale;
    const float dhdu = heightGradient.x * scale;
    const float dhdv = heightGradient.y * scale;
    const float dhdx = dhdu * duvdx.x + dhdv * duvdx.y;
    const float dhdy = dhdu * duvdy.x + dhdv * duvdy.y;
    const float3 n = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
    const float3 r1 = cross(dpdy, n);
    const float3 r2 = cross(n, dpdx);
    const float det = dot(dpdx, r1);
    if (!(abs(det) > 1e-20f))
    {
        return normal;
    }
    const float3 gradient = (dhdx * r1 + dhdy * r2) / det;
    const float3 result = n - gradient;
    return dot(result, result) > 1e-12f ? normalize(result) : n;
}
#endif

GBufferOutput ShadeGBuffer(PSInput3D In, bool frontFace)
{
#if !defined(SHADER_VISIBILITY_RESOLVE)
    // 微分は分岐・discard より前に取る（ディスプレイスメントの法線用）
    const float3 displacementDpdx = ddx(In.WorldPos);
    const float3 displacementDpdy = ddy(In.WorldPos);
    const float2 displacementDuvdx = ddx(In.TexCoord);
    const float2 displacementDuvdy = ddy(In.TexCoord);
#endif
#if GEOMETRIC_SPECULAR_AA
    // Evaluate derivatives before any alpha/backface discard or material-dependent branch.
    // Geometry normals deliberately exclude normal-map and height-map frequencies.
#ifdef SHADER_VISIBILITY_RESOLVE
    float3 geometryNormalDx = VisibilityNormalDx;
    float3 geometryNormalDy = VisibilityNormalDy;
#else
    float3 geometryNormal = GeometricSpecularAA::GeometryNormal(In.Normal.xyz);
    float3 geometryNormalDx = ddx(geometryNormal);
    float3 geometryNormalDy = ddy(geometryNormal);
#endif
    float geometryGradientSquared = GeometricSpecularAA::FiniteGradientSquared(
        dot(geometryNormalDx, geometryNormalDx), dot(geometryNormalDy, geometryNormalDy));
#endif
#ifdef SHADER_GPU_DRIVEN
    uint materialID = gSceneInstances[In.InstanceID].MaterialIndex;
    uint address = materialID * GPU_SCENE_MATERIAL_STRIDE;
    uint4 metadata = gSceneMaterials.Load4(address + 32u);
    uint normalTextureIndex = metadata.y;
#if !defined(SHADER_VISIBILITY_RESOLVE) && !defined(SHADER_NATIVE_OPAQUE_NO_DISCARD)
    // 両面と分かっているマテリアルの専用シェーダーでは消える（discard が無ければ早期深度テストが効きやすい）
    if (!MGSPEC_HAS(MGSPEC_DOUBLE_SIDED) && (metadata.z & 4u) == 0 && !frontFace)
    {
        discard;
    }
#endif
#if defined(MESHLET_DEBUG) || defined(NATIVE_GEOMETRY_DEBUG)
    if (GeometryDebugView != 0)
    {
        return DebugGeometryGBuffer(In, In.Diffuse.rgb);
    }
#endif
    if (VisibilityDebugMode != 0)
    {
        uint4 visibility = gVisibilityDebug[In.InstanceID];
        const float3 palette[8] = {float3(0.1, 1, 0.2), float3(0.1, 0.5, 1), float3(1, 0.8, 0.1),
                                   float3(1, 0.3, 0.1), float3(0.7, 0.2, 1), float3(0.2, 1, 1),
                                   float3(1, 0.2, 0.7), float3(0.8, 0.8, 0.8)};
        return DebugGeometryGBuffer(In, VisibilityDebugMode == 2 ? palette[min(visibility.z, 7u)] : palette[0]);
    }
    int UseTexture = (metadata.z & 1u) != 0;
    int FlipNormal = 0;
    int ShaderClass = metadata.w;
    int MaterialMode = gSceneMaterials.Load(address + 52u);
    float4 surface = asfloat(gSceneMaterials.Load4(address + 16u));
    float mMetallic = surface.x;
    float mRoughness = surface.y;
    float mFresnel = surface.z;
    float ShadowThreshold = LoadSceneMaterialVector(gSceneMaterials, materialID, 1u).w;
    float ShadowSoftness = LoadSceneMaterialVector(gSceneMaterials, materialID, 2u).x;
    float ShadowStrength = LoadSceneMaterialVector(gSceneMaterials, materialID, 2u).y;
#endif
#ifdef SHADER_GPU_DRIVEN
    AssetMaterialParameters assetMaterial = LoadAssetMaterial(materialID);
#else
    AssetMaterialParameters assetMaterial = LoadAssetMaterial(0);
#endif
    AssetParallaxResult pom =
        ApplyAssetParallaxEx(assetMaterial, In.TexCoord, In.WorldPos, In.Normal, In.CameraPos, g_SamplerState);
    float2 materialUv = pom.Uv;
    float materialPartId = MaterialMode == 1 ? ResolveLiveToonMaterialClass(In.Diffuse.a, (float)ShaderClass) : max(In.Diffuse.a, 0.0f);
    // SNI ヘッドマスク: materialPartId + 100.0f でエンコードされている
    float headMask = step(100.0f, materialPartId);
    materialPartId = materialPartId - headMask * 100.0f;
    // マテリアルグラフの描画時評価（3D 位置で評価。GPU 駆動 / Visibility 解決でも同じ）。
    // 入力は UV / 位置 / 法線だけなので先に評価し、グラフが上書きする値はベース側で計算しない
    float3 graphGeometryNormal = In.Normal.xyz * ((FlipNormal != 0) ? -1.0f : 1.0f);
    MaterialGraphVmOutput materialGraph = (MaterialGraphVmOutput)0;
    [branch] if (MaterialGraphProgramSlot(assetMaterial) != 0u)
    {
        MaterialGraphVmInput graphInput;
        graphInput.FaceSign = frontFace ? 1.0f : -1.0f;
        graphInput.DepthSeparation = 1e20f;
        graphInput.WorldPos = In.WorldPos;
        graphInput.PixelPos = In.Position.xy;
#ifdef SHADER_GPU_DRIVEN
        GPUInstanceData graphInstance = gSceneInstances[In.InstanceID];
        MaterialGraphSetObject(graphInput, graphInstance.World, graphInstance.LocalCenter.xyz,
                               graphInstance.LocalExtents.xyz, graphInstance.Entity, graphInstance.Entity != 0xFFFFFFFFu);
        graphInput.MatterProperties = graphInstance.ScienceProperties;
#else
        MaterialGraphSetObject(graphInput, World, ObjectBoundsCenter.xyz,
                               ObjectBoundsExtents.w > 0.5f ? ObjectBoundsExtents.xyz : float3(0, 0, 0),
                               (uint)ObjectBoundsCenter.w, ObjectBoundsExtents.w > 0.5f || ObjectBoundsCenter.w > 0.5f);
#endif
        graphInput.Normal = graphGeometryNormal;
        graphInput.CameraPos = In.CameraPos;
        graphInput.UV = materialUv;
        graphInput.VertexColor = In.Diffuse;
#ifndef SHADER_VISIBILITY_RESOLVE
        g_MaterialGraphClipThreshold = assetMaterial.Surface.w; // 専用シェーダーのマスクの早期切り抜き
#endif
        materialGraph = EvaluateMaterialGraphVm(MaterialGraphProgramSlot(assetMaterial), graphInput, g_SamplerState);
    }
    const uint graphOwned = MaterialGraphOwnedOutputs(materialGraph, assetMaterial);
    float4 baseColor = float4(In.Diffuse.rgb, 1.0f);
    if (assetMaterial.Surface.z > 0.5f)
    {
        baseColor = float4(1, 1, 1, 1);
    }
    // グラフが色を上書きする（不透明）ときは、ベースのテクスチャを読まない
    if (UseTexture != 0 && (graphOwned & 1u) == 0u)
    {
#ifdef SHADER_GPU_DRIVEN
#ifdef SHADER_VISIBILITY_RESOLVE
        baseColor *= SampleMaterialGradCommon(LoadMaterialTexture(SceneTextureIndex(metadata.x)), g_SamplerState, materialUv, VisibilityUvDx, VisibilityUvDy);
#else
        baseColor *= SampleMaterialBiasCommon(LoadMaterialTexture(SceneTextureIndex(metadata.x)), g_SamplerState, materialUv);
#endif
#else
        baseColor *= SampleMaterialBiasCommon(g_Texture, g_SamplerState, materialUv);
#endif
    }

    float assetMetallic = mMetallic;
    float assetRoughness = mRoughness;
    float4 assetEmissionAO;
    ApplyAssetMaterial(assetMaterial, materialUv, g_SamplerState, baseColor, assetMetallic, assetRoughness,
                       assetEmissionAO, graphOwned);
    ApplyMaterialGraphSurface(materialGraph, assetMaterial, baseColor, assetMetallic, assetRoughness, assetEmissionAO);
#if !defined(SHADER_VISIBILITY_RESOLVE) && !defined(SHADER_NATIVE_OPAQUE_NO_DISCARD)
    clip(baseColor.a - 0.01f);
#endif

    float3 normal = In.Normal.xyz * ((FlipNormal != 0) ? -1.0f : 1.0f);
    // グラフが法線を出すときは、変位・法線マップ・高さ法線の結果は使われない（ApplyMaterialGraphNormal は
    // ジオメトリの法線にグラフの法線を適用する）ので計算しない
    [branch] if ((graphOwned & 16u) == 0u)
    {
#if defined(SHADER_GPU_DRIVEN) && !defined(SHADER_VISIBILITY_RESOLVE)
        // ddx/ddy の微分は先頭で取得済みであり、後段の法線処理も暗黙微分に normal を使わない。
        // ヘルパーレーンは超解像のリアルタイム勾配（2x2 クアッドで分担して評価）までは付き合い、
        // 重い変位法線・超解像・セルフシャドウ評価は関数の中で省く（法線はそのまま返る）。
#if __SHADER_TARGET_MAJOR > 6 || (__SHADER_TARGET_MAJOR == 6 && __SHADER_TARGET_MINOR >= 6)
        const bool helperLane = IsHelperLane();
#else
        const bool helperLane = false;
#endif
        if (MGSPEC_HAS(MGSPEC_DISPLACEMENT))
        {
            normal = ApplySceneDisplacementNormal(materialID, In.InstanceID, normal, displacementDpdx, displacementDpdy,
                                                  In.TexCoord, displacementDuvdx, displacementDuvdy, In.WorldPos,
                                                  In.CameraPos, true, helperLane);
        }
#elif !defined(SHADER_VISIBILITY_RESOLVE)
        // CPU 経路（変位 CS で細分化した頂点）：頂点で表せない細部をピクセルで足す
        normal = ApplyDisplacementDetailNormal(normal, displacementDpdx, displacementDpdy, In.TexCoord, displacementDuvdx,
                                               displacementDuvdy, g_SamplerState);
#endif

#ifdef SHADER_GPU_DRIVEN
        bool hasNormalMap = normalTextureIndex != 0xffffffffu && normalTextureIndex >= TextureBase &&
                            normalTextureIndex - TextureBase < 512u;

        // シーン既定のテクスチャは平坦な法線マップではないため、法線としてサンプリングしない。
        [branch] if (hasNormalMap)
        {
            uint textureIndex = SceneTextureIndex(normalTextureIndex);
#ifdef SHADER_VISIBILITY_RESOLVE
            float3 tangentNormal = DecodeTangentNormalSample(
                SampleMaterialGradCommon(LoadMaterialTexture(textureIndex), g_SamplerState, materialUv, VisibilityUvDx, VisibilityUvDy));
#else
            float3 tangentNormal = DecodeTangentNormalSample(
                SampleMaterialBiasCommon(LoadMaterialTexture(textureIndex), g_SamplerState, materialUv));
#endif
            normal = ApplyNormalMapCommon(normal, In.WorldPos, In.TexCoord, ScaleAssetNormal(tangentNormal, assetMaterial));
        }

#else
        if (UseNormalMap != 0)
        {
            float3 tangentNormal = DecodeTangentNormalSample(SampleMaterialBiasCommon(g_NormalTexture, g_SamplerState, materialUv));
            normal = ApplyNormalMapCommon(normal, In.WorldPos, In.TexCoord, ScaleAssetNormal(tangentNormal, assetMaterial));
        }
#endif
        // 法線マップが無いときは POM の高さマップから法線を作る（UV シフトだけでは見た目が変わらないため）。
#ifdef SHADER_GPU_DRIVEN
        if (!hasNormalMap)
#else
        if (UseNormalMap == 0)
#endif
        {
            normal = ApplyAssetHeightNormal(assetMaterial, normal, In.WorldPos, In.TexCoord, materialUv, g_SamplerState);
        }
        normal = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
    }
    normal = ApplyMaterialGraphNormal(materialGraph, assetMaterial, normal, graphGeometryNormal, In.WorldPos, In.TexCoord);

    // 球面法線補間 (SNI): ヘッドマスク (materialPartId + 100 でエンコード) がある部位だけ補間する
    if (headMask > 0.5f)
    {
        float3 sniNormal = SafeNormalizeCommon(In.SniVector, normal);
        normal = lerp(normal, sniNormal, headMask);
    }

    GBufferOutput output;
    output.EmissionAO = assetEmissionAO;
#if defined(SHADER_GPU_DRIVEN) && !defined(SHADER_VISIBILITY_RESOLVE)
    output.EmissionAO.a *= g_DisplacementCavity; // マイクロキャビティ
#endif
    output.Color = baseColor;
    output.Normal = MakeGBufferNormal(normal);
    output.Normal.a = -AssetParallaxRayDistance(pom);
#if defined(SHADER_GPU_DRIVEN) && !defined(SHADER_VISIBILITY_RESOLVE)
    // 地形（チャンク Plane）：影 / AO / 反射レイは面ではなく、ピクセル法線が表す高さ場の点から飛ばす
    output.Normal.a = -max(-output.Normal.a, g_DisplacementRayLift);
#endif

    // ピクセル深度オフセット：GBuffer 深度（ライティング・影・SSAO・反射レイの始点）を凹凸の奥へ。
    output.Depth = AssetParallaxPixelDepth(pom, In.WorldPos, In.CameraPos, saturate(In.Position.z));

    bool usePartParams = MaterialMode != 1;
    output.Material.r = assetMetallic;
    output.Material.g = assetRoughness;
    output.Material.b = mFresnel;
    output.Material.a = materialPartId;
    output.Shadow.r = ShadowThreshold;
    output.Shadow.g = ShadowSoftness;
    output.Shadow.b = ShadowStrength;
    output.Shadow.a = EncodeShadingModel(assetMaterial, 0.0f);
    if (usePartParams)
    {
#ifdef SHADER_GPU_DRIVEN
        MaterialPartShaderParams partParams = LoadGpuDrivenPart(materialID, materialPartId);
#else
        MaterialPartShaderParams partParams = ResolveMaterialPartParams(materialPartId);
#endif
        output.Material.r = partParams.Basic.x;
        output.Material.g = partParams.Basic.y;
        output.Material.b = partParams.Basic.z;
        output.Shadow.r = partParams.Shadow0.x;
        output.Shadow.g = partParams.Shadow0.y;
        output.Shadow.b = partParams.Shadow0.z;
    }
#if GEOMETRIC_SPECULAR_AA
    output.Material.g = GeometricSpecularAA::FilterMaterialRoughness(
        output.Material.g, geometryGradientSquared, materialPartId);
#endif
    // ライブトゥーンのマテリアルテクスチャ（Def / 顔陰影反転 / 質感ランプ）。非トゥーン面ではロードと計算を省く。
    [branch] if (IsLiveToonClass(materialPartId) && !IsLiveToonEyeClass(materialPartId))
    {
#ifdef SHADER_GPU_DRIVEN
        uint4 liveToonTextures = asuint(LoadSceneMaterialVector(gSceneMaterials, materialID, 190u));
        float4 liveToonParams = LoadSceneMaterialVector(gSceneMaterials, materialID, 191u);
        uint4 liveToonTextures2 = asuint(LoadSceneMaterialVector(gSceneMaterials, materialID, 193u));
        float4 liveToonParams2 = LoadSceneMaterialVector(gSceneMaterials, materialID, 194u);
#else
        uint4 liveToonTextures = LiveToonTextures;
        float4 liveToonParams = LiveToonMaterialParams;
        uint4 liveToonTextures2 = LiveToonTextures2;
        float4 liveToonParams2 = LiveToonParams2;
#endif
        LiveToonMaterialSurface toonSurface;
        toonSurface.Albedo = output.Color.rgb;
        toonSurface.ShadowThreshold = output.Shadow.r;
        toonSurface.ShadowSoftness = output.Shadow.g;
        toonSurface.Roughness = output.Material.g;
        toonSurface.Extra = LiveToonExtraDefault();
        ApplyLiveToonMaterialTextures(liveToonTextures, liveToonParams, liveToonTextures2, liveToonParams2, materialUv,
                                      normal, SurfaceViewDirectionCommon(In.WorldPos, In.CameraPos), materialPartId,
                                      output.Material.r, g_SamplerState, toonSurface);
        output.Color.rgb = toonSurface.Albedo;
        output.Shadow.r = toonSurface.ShadowThreshold;
        output.Shadow.g = toonSurface.ShadowSoftness;
        output.Material.g = toonSurface.Roughness;
        // 学マス方式の拡張データは、トゥーンが使わない Material.r（メタリック）/ .b（フレネル）に詰める。
        // ライティング（DeferredLightingPS）で UnpackLiveToonExtra して g_LiveToonExtra に戻す。
        if (toonSurface.Extra.Valid)
        {
            PackLiveToonExtra(toonSurface.Extra, output.Material.r, output.Material.b);
        }
    }
    // POM セルフシャドウ（主光源）。
    WriteAssetParallaxSelfShadow(pom, In.WorldPos, g_SamplerState, output.Shadow, output.Material.a);
#if defined(SHADER_GPU_DRIVEN) && !defined(SHADER_VISIBILITY_RESOLVE)
    // 高さマップのセルフシャドウ（PBR のみ。POM が書いた可視率とは小さい方を取る）
    if (g_DisplacementSelfShadow < 0.999f && abs(output.Material.a - 11.0f) < 0.5f)
    {
        const float pomVisibility = output.Shadow.r > 0.999f ? output.Shadow.b : 1.0f;
        output.Shadow.r = 1.0f;
        output.Shadow.b = min(pomVisibility, g_DisplacementSelfShadow);
    }
#endif
#ifdef SHADER_GPU_DRIVEN
    const GPUInstanceData matterInstance = gSceneInstances[In.InstanceID];
    const float oxide = saturate(matterInstance.ScienceProperties.y) * matterInstance.ScienceEmission.w;
    const float3 hematite = float3(0.24f, 0.065f, 0.035f);
    output.Color.rgb = lerp(output.Color.rgb, hematite, oxide);
    output.EmissionAO.rgb += matterInstance.ScienceEmission.rgb;
#endif
    output.Color.a = EncodeGBufferBaseColorAlpha(assetMaterial, 1.0f);
    return output;
}

#ifdef SHADER_VISIBILITY_RESOLVE
GBufferOutput main(PSInput3D In, bool frontFace : SV_IsFrontFace)
{
    return ShadeGBuffer(In, frontFace);
}
#else
GBufferDepthOutput main(PSInput3D In, bool frontFace : SV_IsFrontFace)
{
    GBufferOutput shaded = ShadeGBuffer(In, frontFace);
    GBufferDepthOutput output;
    output.Color = shaded.Color;
    output.Normal = shaded.Normal;
    output.Depth = shaded.Depth;
    output.Material = shaded.Material;
    output.Shadow = shaded.Shadow;
    output.EmissionAO = shaded.EmissionAO;
    output.HardwareDepth = min(shaded.Depth.x, In.Position.z);
    return output;
}
#endif
