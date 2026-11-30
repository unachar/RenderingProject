#ifndef MATERIAL_SURFACE_INCLUDED
#define MATERIAL_SURFACE_INCLUDED
// ---------------------------------------------------------------------------------------------------------
// マテリアルの機能による専用化（MaterialGraphSpecialization）。専用シェーダーのラッパーが MG_SPEC_FEATURES を定義する。
// ビットが 0 の機能はそのマテリアルで使われないことが分かっているので、コードごと消える（分岐・サンプル・
// レジスタが減り、同時に動けるスレッドが増える）。汎用シェーダーでは全部 true で、従来と同じ。
//  bit0 POM / bit1 色ノイズ / bit2 法線ノイズ / bit3 金属度・粗さテクスチャ / bit4 AO テクスチャ /
//  bit5 発光テクスチャ / bit6 ディスプレイスメント / bit7 両面、bit8-9 = サーフェス（0 不透明 1 マスク 2 半透明）
// C++ の MaterialManager::SpecializationFeatures と一致させる
// ---------------------------------------------------------------------------------------------------------
#ifdef MG_SPEC_FEATURES
#define MGSPEC_ASSET true
#define MGSPEC_HAS(bit) ((MG_SPEC_FEATURES & (bit)) != 0u)
#define MGSPEC_SURFACE(runtimeValue) ((uint)((MG_SPEC_FEATURES >> 8u) & 3u))
#else
#define MGSPEC_ASSET false
#define MGSPEC_HAS(bit) true
#define MGSPEC_SURFACE(runtimeValue) (runtimeValue)
#endif
#define MGSPEC_POM 1u
#define MGSPEC_COLOR_NOISE 2u
#define MGSPEC_NORMAL_NOISE 4u
#define MGSPEC_METALLIC_TEXTURE 8u
#define MGSPEC_AO_TEXTURE 16u
#define MGSPEC_EMISSIVE_TEXTURE 32u
#define MGSPEC_DISPLACEMENT 64u
#define MGSPEC_DOUBLE_SIDED 128u
#define MGSPEC_HEIGHT_NOISE 1024u // 高さがノイズ（0 = 高さテクスチャ。POM のノイズ評価器が消える）
#include "ToonLighting.hlsli"
// ラスターシェーダーと GPU 駆動シェーダーで同じテクスチャヒープとパラメーターレイアウトを使う。
#include "MaterialTextureHeap.hlsli"
struct AssetMaterialParameters
{
    float4 BaseColor;
    float4 Surface;
    float4 Emission;
    uint4 Textures;
    ProceduralTexture::Parameters Noise[3];
    float4 Parallax; // UV depth, maximum steps, heap-relative height texture index, heap base.
};

ProceduralTexture::Parameters LoadAssetNoise(uint materialID, uint channel)
{
#ifndef SHADER_GPU_DRIVEN
    return AssetNoise[channel];
#else
    uint start = 151u + channel * 13u;
    float4 v[13];
    [unroll] for (uint i = 0; i < 13u; ++i)
        v[i] = LoadSceneMaterialVector(gSceneMaterials, materialID, start + i);
    ProceduralTexture::Parameters p;
    p.Width = asuint(v[0].x); p.Height = asuint(v[0].y); p.Kind = asuint(v[0].z); p.Output = asuint(v[0].w);
    p.BasisType = asuint(v[1].x); p.Fractal = asuint(v[1].y); p.Seed = asuint(v[1].z); p.Tileable = asuint(v[1].w);
    p.Frequency = v[2].x; p.Octaves = asint(v[2].y); p.Lacunarity = v[2].z; p.Gain = v[2].w;
    p.WarpStrength = v[3].x; p.RidgeOffset = v[3].y; p.Contrast = v[3].z; p.Bias = v[3].w;
    p.ColorA = v[4]; p.ColorB = v[5]; p.ColorC = v[6];
    p.Turbulence = v[7].x; p.RingCount = v[7].y; p.Mortar = v[7].z; p.Time = v[7].w;
    p.BricksX = asint(v[8].x); p.BricksY = asint(v[8].y); p.Pattern = asint(v[8].z); p.RepeatX = asint(v[8].w);
    p.RepeatY = asint(v[9].x); p.PatternSize = v[9].y; p.PatternSoftness = v[9].z; p.NormalStrength = v[9].w;
    p.Choppiness = v[10].x; p.Coverage = v[10].y; p.CloudSoftness = v[10].z; p.Padding = v[10].w;
    p.PreviewSize = asuint(v[11].x); p.Tiles = asuint(v[11].y); p.Padding1 = asuint(v[11].z); p.Padding2 = asuint(v[11].w);
    p.Direction = v[12].x; p.Anisotropy = v[12].y; p.KernelFrequency = v[12].z; p.Phase = v[12].w;
    return p;
#endif
}

AssetMaterialParameters LoadAssetMaterial(uint materialID)
{
    AssetMaterialParameters result;
    [unroll] for (uint channel = 0; channel < 3; ++channel)
        result.Noise[channel] = LoadAssetNoise(materialID, channel);
#ifdef SHADER_GPU_DRIVEN
    result.BaseColor = LoadSceneMaterialVector(gSceneMaterials, materialID, 146u);
    result.Surface = LoadSceneMaterialVector(gSceneMaterials, materialID, 147u);
    result.Emission = LoadSceneMaterialVector(gSceneMaterials, materialID, 148u);
    result.Textures = asuint(LoadSceneMaterialVector(gSceneMaterials, materialID, 149u));
    result.Parallax = LoadSceneMaterialVector(gSceneMaterials, materialID, 150u);
#else
    result.BaseColor = AssetBaseColor;
    result.Surface = AssetSurface;
    result.Emission = AssetEmission;
    result.Textures = AssetTextures;
    result.Parallax = AssetParallax;
#endif
    return result;
}

// 高さテクスチャだけを読む版。ノイズ評価器を含まないので、ループ内で複数回展開しても DXIL が膨らまない。
float SampleParallaxDepthTexture(Texture2D heightTexture, float2 uv, float2 uvDx, float2 uvDy,
                                 SamplerState materialSampler)
{
    return 1.0f - saturate(heightTexture.SampleGrad(materialSampler, uv, uvDx, uvDy).r);
}

// POM の高さテクスチャのミップ（SampleGrad と同じ規則：異方性 16 倍までの短軸寄り）。
// 探索の全サンプルで同じ値なので 1 回だけ求め、ループ内は SampleLevel で読む。
// SampleGrad は多くの GPU でサンプラーのレートが落ち（勾配の転送・異方性の多重タップ）、POM の何十回もの読み込みで効く。
// 異方性の多重タップ（長軸方向の平均）は省くので、斜めから見た高さがわずかに鋭くなる（ミップは同じ）。
float ParallaxHeightLod(Texture2D heightTexture, float2 uvDx, float2 uvDy, out float2 texels)
{
    uint width, height, levels;
    heightTexture.GetDimensions(0u, width, height, levels);
    texels = float2(max(width, 1u), max(height, 1u));
    float2 dx = uvDx * texels;
    float2 dy = uvDy * texels;
    float px = dot(dx, dx);
    float py = dot(dy, dy);
    float major = max(px, py);
    float minor = max(min(px, py), 1e-20f);
    float ratio = min(major / minor, 256.0f); // 異方性 16 倍（長さの比の 2 乗）
    float lod = 0.5f * log2(max(major / ratio, 1e-20f));
    return clamp(lod, 0.0f, (float)max(levels, 1u) - 1.0f);
}

float SampleParallaxDepthLevel(Texture2D heightTexture, float2 uv, float lod, SamplerState materialSampler)
{
    return 1.0f - saturate(heightTexture.SampleLevel(materialSampler, uv, lod).r);
}

// POM の結果。UV だけでなく、ピクセル深度オフセットとセルフシャドウに必要な接空間とヒット深度を返す。
struct AssetParallaxResult
{
    float2 Uv;          // ずらした UV
    float HitDepth;     // ヒット位置の深さ（0 = 元の面、1 = 最深部）
    float DepthScale;   // UV 単位の深さ（地平線フェード込み）
    float Facing;       // dot(N, V)
    float WorldPerUv;   // UV 1 単位あたりのワールド長
    float3 Tangent;
    float3 Bitangent;
    float3 Normal;
    float2 UvDx;
    float2 UvDy;
    uint HeightIndex;
    ProceduralTexture::Parameters HeightNoise;
    uint MaxSteps;
    float PixelsPerUv;  // UV 1 単位あたりの画素数（セルフシャドウのステップ数を画面上の長さで決める）
    float HeightLod;    // 高さテクスチャのミップ（ParallaxHeightLod。ノイズのときは 0）
    float TexelsPerUv;  // そのミップでの UV 1 単位あたりのテクセル数（ノイズのときは最細オクターブ周波数の 2 倍）
    bool Active;
};

AssetParallaxResult ApplyAssetParallaxEx(AssetMaterialParameters material, float2 uv, float3 worldPos,
                                         float3 meshNormal, float3 cameraPos, SamplerState materialSampler)
{
#ifdef SHADER_VISIBILITY_RESOLVE
    float2 uvDx = VisibilityUvDx;
    float2 uvDy = VisibilityUvDy;
    float3 worldDx = VisibilityWorldDx;
    float3 worldDy = VisibilityWorldDy;
#else
    float2 uvDx = ddx(uv);
    float2 uvDy = ddy(uv);
    float3 worldDx = ddx(worldPos);
    float3 worldDy = ddy(worldPos);
#endif
    AssetParallaxResult result = (AssetParallaxResult)0;
    result.Uv = uv;
    result.UvDx = uvDx;
    result.UvDy = uvDy;
    result.Active = false;
    // Mask coverage and shadow passes use the original UVs; keep those materials aligned.
    if (!MGSPEC_HAS(MGSPEC_POM) || material.Surface.z < 0.5f || (material.Textures.w & 3u) != 0u ||
        material.Parallax.x <= 0.0f ||
        (material.Noise[2].Width == 0 && (material.Parallax.z < 0.0f || material.Parallax.z >= 512.0f)))
    {
        return result;
    }
    float determinant = uvDx.x * uvDy.y - uvDx.y * uvDy.x;
    if (abs(determinant) < 1e-18f)
    {
        return result;
    }
    float3 normal = SafeNormalizeCommon(meshNormal, float3(0, 1, 0));
    float3 tangent = (worldDx * uvDy.y - worldDy * uvDx.y) / determinant;
    tangent -= normal * dot(normal, tangent);
    float3 uvBitangent = (worldDy * uvDx.x - worldDx * uvDy.x) / determinant;
    if (dot(tangent, tangent) < 1e-12f || dot(uvBitangent, uvBitangent) < 1e-12f)
    {
        return result;
    }
    // dP/du・dP/dv の長さ（UV → ワールドの縮尺）。深度オフセットをワールド長に直すのに使う。
    float worldPerUv = sqrt(length(tangent) * length(uvBitangent));
    tangent = normalize(tangent);
    float3 bitangent = normalize(cross(normal, tangent));
    if (dot(bitangent, uvBitangent) < 0.0f)
    {
        bitangent = -bitangent;
    }
    float3 viewDirection = SurfaceViewDirectionCommon(worldPos, cameraPos);
    float facing = dot(normal, viewDirection);
    if (facing <= 0.0f)
    {
        return result;
    }
    // Fade before the horizon to prevent an unbounded offset and unstable texture traversal.
    float depthScale = clamp(material.Parallax.x, 0.0f, 0.2f) * smoothstep(0.02f, 0.15f, facing);
    if (depthScale <= 0.0f)
    {
        return result;
    }
    float2 offset = float2(dot(viewDirection, tangent), dot(viewDirection, bitangent)) *
                    (depthScale / max(facing, 0.1f));
    // 最深部での視差のずれを画素数に直す（|determinant| = 1 画素あたりの UV 面積）。
    float pixelsPerUv = rsqrt(abs(determinant));
    float shiftPixels = length(offset) * pixelsPerUv;
    // ずれが 1 画素に満たない遠景では、POM を回しても見た目が変わらないので止める。
    // 境界は深さごとフェードさせ、ON/OFF の切り替わりでポップしないようにする。
    float pixelFade = smoothstep(0.25f, 1.0f, shiftPixels);
    if (pixelFade <= 0.0f)
    {
        return result;
    }
    depthScale *= pixelFade;
    offset *= pixelFade;
    shiftPixels *= pixelFade;
    uint maxSteps = (uint)clamp(round(material.Parallax.y), 8.0f, 1024.0f);
    uint viewSteps = (uint)ceil(lerp((float)maxSteps, 8.0f, saturate(facing)));
    uint heightIndex = (uint)material.Parallax.z;
    const bool heightNoise = MGSPEC_HAS(MGSPEC_HEIGHT_NOISE) && material.Noise[2].Width != 0;
    // 高さテクスチャのミップと、そのミップでのテクセル密度（ノイズは解像度を持たないので画素だけで決める）
    float heightLod = 0.0f;
    float texelsPerUv = 1e9f;
    [branch] if (heightNoise)
    {
        // ノイズは最も細かいオクターブの 1 周期より細かい凹凸を持たないので、1 周期を 2 テクセルとみなす。
        // これが無いと拡大表示でステップ数が画素数に比例して増え続け（最大 MaxSteps 回のノイズ評価）、
        // 接近するほど GBuffer が重くなる。
        texelsPerUv = 2.0f * ProceduralTexture::FinestNoiseFrequency(material.Noise[2]);
    }
    else
    {
        float2 texels;
        heightLod = ParallaxHeightLod(LoadMaterialTexture(heightIndex), uvDx, uvDy, texels);
        texelsPerUv = max(texels.x, texels.y) * exp2(-heightLod);
    }
    // ステップ数：高さはミップで画素幅にぼけているので 1 ステップ 1 画素より細かく刻んでも変わらない。
    // さらに近景（拡大表示）では 1 テクセルが何画素にもなり、テクセル間はバイリニアで滑らかなので、
    // 1 テクセルに 2 ステップあれば交差を取りこぼさない（最後は二分探索で詰める）。
    float shiftTexels = length(offset) * texelsPerUv;
    float wantedSteps = min(ceil(shiftPixels), ceil(shiftTexels * 2.0f));
    uint steps = min(viewSteps, (uint)clamp(wantedSteps, 8.0f, 1024.0f));
    float layerStep = rcp((float)steps);
    float2 uvStep = offset * layerStep;
    // 層 i（深さ i / steps、UV = uv - uvStep * i）で「高さ - 層の深さ」が初めて 0 以下になる層を探す。
    // 層 steps では深さ 1 になるので、必ずどこかで交差する。
    uint hitIndex = steps;
    float difference = 0.0f;          // 交差した層での差（<= 0）
    float previousDifference = 0.0f;  // その 1 つ手前の層での差（> 0、層 0 で交差したときは 0）
    float hitLayer = 0.0f;
    [branch] if (!heightNoise)
    {
        // 高さテクスチャ：4 層ずつまとめてフェッチし、サンプルの待ち時間を重ねる（SampleLevel）。
        // 範囲外のレーンは層 steps に丸める（必ず交差扱いになり、手前の交差が優先される）。
        Texture2D heightTexture = LoadMaterialTexture(heightIndex);
        [loop] for (uint first = 0u; first <= steps; first += 4u)
        {
            float4 layer = min(float4(first, first + 1u, first + 2u, first + 3u), (float)steps);
            float4 laneDifference;
            [unroll] for (uint lane = 0u; lane < 4u; ++lane)
            {
                laneDifference[lane] =
                    SampleParallaxDepthLevel(heightTexture, uv - uvStep * layer[lane], heightLod, materialSampler) -
                    layer[lane] * layerStep;
            }
            bool4 crossed = laneDifference <= 0.0f;
            if (any(crossed))
            {
                uint hitLane = crossed.x ? 0u : (crossed.y ? 1u : (crossed.z ? 2u : 3u));
                hitIndex = first + hitLane;
                difference = laneDifference[hitLane];
                previousDifference = hitLane == 0u ? previousDifference : laneDifference[hitLane - 1u];
                break;
            }
            previousDifference = laneDifference.w;
        }
        hitLayer = (float)hitIndex;
        if (hitIndex > 0u)
        {
            // 交差した区間を二分探索で 1/8 まで詰める（従来の 8 分割の線形探索：最大 7 回 → 3 回）。
            // 区間の両端は (前, 後) = (> 0, <= 0) を保つ
            float low = (float)(hitIndex - 1u);
            float high = (float)hitIndex;
            float lowDifference = previousDifference;
            float highDifference = difference;
            [unroll] for (uint refinement = 0u; refinement < 3u; ++refinement)
            {
                float middle = 0.5f * (low + high);
                float middleDifference =
                    SampleParallaxDepthLevel(heightTexture, uv - uvStep * middle, heightLod, materialSampler) -
                    middle * layerStep;
                if (middleDifference <= 0.0f)
                {
                    high = middle;
                    highDifference = middleDifference;
                }
                else
                {
                    low = middle;
                    lowDifference = middleDifference;
                }
            }
            float interval = lowDifference - highDifference;
            float previousWeight = interval > 1e-6f ? saturate(-highDifference / interval) : 0.0f;
            hitLayer = high - (high - low) * previousWeight;
        }
    }
    else
    {
        // ノイズ：評価器が大きいので呼び出し箇所は 1 つに保つ（粗い探索と二分探索を同じループで行う）
        float low = 0.0f;
        float high = 0.0f;
        float lowDifference = 0.0f;
        float highDifference = 0.0f;
        uint refinement = 0u;
        bool found = false;
        uint layerIndex = 0u;
        [loop] for (uint iteration = 0u; iteration <= steps + 3u; ++iteration)
        {
            float layer = found ? 0.5f * (low + high) : (float)layerIndex;
            float layerDifference =
                1.0f - ProceduralTexture::Scalar(material.Noise[2], uv - uvStep * layer) - layer * layerStep;
            if (!found)
            {
                if (layerDifference <= 0.0f || layerIndex == steps)
                {
                    found = true;
                    high = layer;
                    highDifference = layerDifference;
                    low = layerIndex > 0u ? layer - 1.0f : layer;
                    lowDifference = previousDifference;
                    if (layerIndex == 0u)
                    {
                        break;
                    }
                }
                else
                {
                    previousDifference = layerDifference;
                    ++layerIndex;
                }
                continue;
            }
            if (layerDifference <= 0.0f)
            {
                high = layer;
                highDifference = layerDifference;
            }
            else
            {
                low = layer;
                lowDifference = layerDifference;
            }
            if (++refinement >= 3u)
            {
                break;
            }
        }
        float interval = lowDifference - highDifference;
        float previousWeight = interval > 1e-6f && high > low ? saturate(-highDifference / interval) : 0.0f;
        hitLayer = high - (high - low) * previousWeight;
    }
    result.Uv = uv - uvStep * hitLayer;
    result.HitDepth = saturate(hitLayer * layerStep);
    result.DepthScale = depthScale;
    result.Facing = facing;
    result.WorldPerUv = worldPerUv;
    result.Tangent = tangent;
    result.Bitangent = bitangent;
    result.Normal = normal;
    result.HeightIndex = heightIndex;
    result.HeightNoise = material.Noise[2];
    result.MaxSteps = maxSteps;
    result.PixelsPerUv = pixelsPerUv;
    result.HeightLod = heightLod;
    result.TexelsPerUv = texelsPerUv;
    result.Active = true;
    return result;
}

float2 ApplyAssetParallax(AssetMaterialParameters material, float2 uv, float3 worldPos, float3 meshNormal,
                         float3 cameraPos, SamplerState materialSampler)
{
    return ApplyAssetParallaxEx(material, uv, worldPos, meshNormal, cameraPos, materialSampler).Uv;
}

// ピクセル深度オフセット：POM のヒット点（面の奥）をワールドへ戻し、その深度を返す。
// 結果は常に fallbackDepth 以下（Reverse-Z・GREATER 比較で SV_DepthLessEqual の条件を満たす）。
// 接地部分の影・SSAO・ライティングの位置復元・反射レイの始点が凹凸に一致する。
float AssetParallaxRayDistance(AssetParallaxResult pom)
{
    if (!pom.Active)
    {
        return 0.0f;
    }
    return pom.HitDepth * pom.DepthScale * pom.WorldPerUv / max(pom.Facing, 0.1f);
}

float AssetParallaxPixelDepth(AssetParallaxResult pom, float3 worldPos, float3 cameraPos, float fallbackDepth)
{
    if (!pom.Active || pom.HitDepth <= 0.0f)
    {
        return fallbackDepth;
    }
    float3 viewDirection = SurfaceViewDirectionCommon(worldPos, cameraPos);
    // POM の UV ずれ（HitDepth * DepthScale / facing）と同じ距離だけ視線方向へ潜る。
    float distance = AssetParallaxRayDistance(pom);
    float3 displaced = worldPos - viewDirection * distance;
    float4 clip = mul(mul(float4(displaced, 1.0f), View), Projection);
    if (clip.w <= 1e-6f)
    {
        return fallbackDepth;
    }
    return min(saturate(clip.z / clip.w), fallbackDepth);
}

// POM セルフシャドウ：ヒット点からライト方向へ高さマップをたどり、手前の凸部による遮蔽を求める。
// 返り値は可視率（1 = 遮蔽なし）。距離に応じて柔らかくする（Tatarchuk 2006 の soft shadow）。
float AssetParallaxSelfShadow(AssetParallaxResult pom, float3 lightDirection, SamplerState materialSampler)
{
    if (!pom.Active || pom.HitDepth <= 1e-3f)
    {
        return 1.0f;
    }
    float3 lightTS = float3(dot(lightDirection, pom.Tangent), dot(lightDirection, pom.Bitangent),
                            dot(lightDirection, pom.Normal));
    if (lightTS.z <= 0.0f)
    {
        return 1.0f; // 裏側からの光は N·L が 0 にするので、ここでは扱わない
    }
    // 深さ 1 上るごとの UV 移動量。寝た光で発散しないよう z を下限で抑える。
    float2 uvPerDepth = lightTS.xy / max(lightTS.z, 0.05f) * pom.DepthScale;
    // 交差補間で求めた深さは実際の高さより奥に入ることがある。
    // 同じ UV の高さへ戻してから光をたどり、自分自身を遮蔽物として数えない。
    const float depthBias = 0.002f;
    bool heightTextureSource = !MGSPEC_HAS(MGSPEC_HEIGHT_NOISE) || pom.HeightNoise.Width == 0;
    // ステップ数：従来の上限（MaxSteps / 2、6〜32）を、光方向にたどる長さ（1 ステップ 1 画素、
    // 拡大表示では 1 テクセル 2 ステップ）で抑える
    float maxShadowSteps = clamp(round(pom.MaxSteps * 0.5f), 6.0f, 32.0f);
    float shadowShiftUv = length(uvPerDepth);
    // saturate(shadow * 8) が 1 になる値。これを超えたら以降のサンプルは結果を変えないので打ち切る。
    const float fullShadow = 0.125f;
    float shadow = 0.0f;
    [branch] if (heightTextureSource)
    {
        Texture2D heightTexture = LoadMaterialTexture(pom.HeightIndex);
        float startDepth = SampleParallaxDepthLevel(heightTexture, pom.Uv, pom.HeightLod, materialSampler);
        // 遮蔽量は (光線の深さ - 面の深さ - バイアス) で、光線の深さは startDepth 以下。
        // 上面付近では面の深さ >= 0 なので必ず 0 以下になり、遮蔽は起きない。
        float shiftPixels = shadowShiftUv * startDepth * pom.PixelsPerUv;
        float shiftTexels = shadowShiftUv * startDepth * pom.TexelsPerUv;
        // 光方向のずれが半画素・半テクセルに満たないときは、ほぼ同じ点を読み直すだけで遮蔽は生じない
        if (startDepth <= depthBias || min(shiftPixels, shiftTexels) < 0.5f)
        {
            return 1.0f;
        }
        uint steps = (uint)clamp(min(ceil(shiftPixels), ceil(shiftTexels * 2.0f)), 6.0f, maxShadowSteps);
        float stepRcp = rcp((float)steps);
        // 4 サンプルずつまとめてフェッチする。範囲外のレーンは fraction = 1（重み 0）に丸める。
        [loop] for (uint first = 1u; first <= steps; first += 4u)
        {
            [unroll] for (uint lane = 0u; lane < 4u; ++lane)
            {
                float fraction = min((float)(first + lane) * stepRcp, 1.0f);
                float rayDepth = startDepth * (1.0f - fraction);
                float2 sampleUv = pom.Uv + uvPerDepth * (startDepth - rayDepth);
                float surfaceDepth = SampleParallaxDepthLevel(heightTexture, sampleUv, pom.HeightLod, materialSampler);
                // 面が光線より上（深さが浅い）なら遮蔽。ヒット点に近い遮蔽ほど影を濃くする。
                shadow = max(shadow, (rayDepth - surfaceDepth - depthBias) * (1.0f - fraction));
            }
            if (shadow >= fullShadow)
            {
                break;
            }
        }
    }
    else
    {
        // ノイズ：評価器の呼び出し箇所は 1 つ（i = 0 で開始点の深さを読む）
        float startDepth = 0.0f;
        uint steps = 6u;
        float stepRcp = 1.0f / 6.0f;
        [loop] for (uint i = 0u; i <= steps; ++i)
        {
            float fraction = (float)i * stepRcp;
            float rayDepth = startDepth * (1.0f - fraction);
            float2 sampleUv = pom.Uv + uvPerDepth * (startDepth - rayDepth);
            float surfaceDepth = 1.0f - ProceduralTexture::Scalar(pom.HeightNoise, sampleUv);
            if (i == 0u)
            {
                startDepth = surfaceDepth;
                float shiftPixels = shadowShiftUv * startDepth * pom.PixelsPerUv;
                if (startDepth <= depthBias || shiftPixels < 0.5f)
                {
                    return 1.0f;
                }
                float shiftTexels = shadowShiftUv * startDepth * pom.TexelsPerUv;
                steps = (uint)clamp(min(ceil(shiftPixels), ceil(shiftTexels * 2.0f)), 6.0f, maxShadowSteps);
                stepRcp = rcp((float)steps);
                continue;
            }
            shadow = max(shadow, (rayDepth - surfaceDepth - depthBias) * (1.0f - fraction));
            if (shadow >= fullShadow)
            {
                break;
            }
        }
    }
    return 1.0f - saturate(shadow * 8.0f);
}

// セルフシャドウを計算する主光源（LightParams b1 の先頭ライト）の方向。
// GPU 駆動のルートシグネチャは POM_LIGHT_CBV を定義したシェーダーだけ b1 を持つ。
#if !defined(SHADER_GPU_DRIVEN) || defined(POM_LIGHT_CBV)
#define POM_HAS_MAIN_LIGHT 1
float3 PomMainLightDirection(float3 worldPos)
{
    if (LightPositionType.w < 0.5f)
    {
        return SafeNormalizeCommon(LightDirection.xyz, float3(0.0f, 1.0f, 0.0f));
    }
    return SafeNormalizeCommon(LightPositionType.xyz - worldPos, float3(0.0f, 1.0f, 0.0f));
}
#endif

// PBR: r=1 marker / b=visibility. Toon: preserve authored RGB and store
// occlusion in alpha (the PBR shading-model channel is unused for classes 1..4).
void WriteAssetParallaxSelfShadow(AssetParallaxResult pom, float3 worldPos, SamplerState materialSampler,
                                  inout float4 shadowGBuffer, float materialClass = 11.0f)
{
    if (IsLiveToonClass(materialClass))
    {
        float visibility = 1.0f;
#ifdef POM_HAS_MAIN_LIGHT
        if (pom.Active)
        {
            visibility = AssetParallaxSelfShadow(pom, PomMainLightDirection(worldPos), materialSampler);
        }
#endif
        shadowGBuffer = PackLiveToonPomShadow(shadowGBuffer, visibility);
        return;
    }
#ifdef POM_HAS_MAIN_LIGHT
    if (pom.Active && abs(materialClass - 11.0f) < 0.5f)
    {
        shadowGBuffer.r = 1.0f;
        shadowGBuffer.b = AssetParallaxSelfShadow(pom, PomMainLightDirection(worldPos), materialSampler);
    }
#endif
}

bool AssetParallaxEnabled(AssetMaterialParameters material)
{
    return MGSPEC_HAS(MGSPEC_POM) && material.Surface.z > 0.5f && (material.Textures.w & 3u) == 0u &&
           material.Parallax.x > 0.0f &&
           (material.Noise[2].Width != 0 || (material.Parallax.z >= 0.0f && material.Parallax.z < 512.0f));
}

// POM は UV をずらすだけなので、ベースカラー／法線マップが無いと見た目が一切変わらない。
// 法線マップ未設定時は高さマップの勾配から接空間法線を作り、凹凸をライティングに反映する。
// 高さ h（白=1）を UV 単位の深さ D でスケールすると、ワールド勾配は D * dh/du となり
// メッシュのスケールに依存しない（ParallaxDepth と見た目の深さが一致する）。
float3 ApplyAssetHeightNormal(AssetMaterialParameters material, float3 normal, float3 worldPos, float2 texCoord,
                              float2 materialUv, SamplerState materialSampler)
{
#ifdef SHADER_VISIBILITY_RESOLVE
    float2 uvDx = VisibilityUvDx;
    float2 uvDy = VisibilityUvDy;
#else
    float2 uvDx = ddx(texCoord);
    float2 uvDy = ddy(texCoord);
#endif
    bool normalNoise = MGSPEC_HAS(MGSPEC_NORMAL_NOISE) && material.Surface.z > 0.5f && material.Noise[1].Width != 0;
    if (!normalNoise && !AssetParallaxEnabled(material)) return normal;
    ProceduralTexture::Parameters noise = material.Noise[2];
    if (normalNoise) noise = material.Noise[1];
    uint heightIndex = (uint)material.Parallax.z;
    float2 footprint = float2(max(abs(uvDx.x), abs(uvDy.x)), max(abs(uvDx.y), abs(uvDy.y)));
    // 高さ（白 = 1）の uv 勾配
    float2 heightSlope;
    [branch] if (noise.Width == 0 || (!normalNoise && !MGSPEC_HAS(MGSPEC_HEIGHT_NOISE)))
    {
        // 高さテクスチャ：4 サンプルを展開して同時にフェッチする（テクスチャ読み取りだけなので DXIL は小さい）。
        Texture2D heightTexture = LoadMaterialTexture(heightIndex);
        float2 texels;
        const float lod = ParallaxHeightLod(heightTexture, uvDx, uvDy, texels);
        const float2 e = max(1.0f / texels, footprint);
        float4 samples;
        samples.x = 1.0f - SampleParallaxDepthLevel(heightTexture, materialUv - float2(e.x, 0.0f), lod, materialSampler);
        samples.y = 1.0f - SampleParallaxDepthLevel(heightTexture, materialUv + float2(e.x, 0.0f), lod, materialSampler);
        samples.z = 1.0f - SampleParallaxDepthLevel(heightTexture, materialUv - float2(0.0f, e.y), lod, materialSampler);
        samples.w = 1.0f - SampleParallaxDepthLevel(heightTexture, materialUv + float2(0.0f, e.y), lod, materialSampler);
        heightSlope = float2(samples.y - samples.x, samples.w - samples.z) / (2.0f * e);
    }
    else
    {
        // ノイズの高さは Scalar そのもの（SampleParallaxDepth = 1 - Scalar）。勾配は自動微分か中心差分で求める
        heightSlope = ProceduralTexture::Slope(noise, materialUv, max(0.00001.xx, footprint));
    }
    float scale = normalNoise ? noise.NormalStrength * material.Surface.x / 256.0f : clamp(material.Parallax.x, 0.0f, 0.2f);
    float2 slope = heightSlope * scale;
    float3 tangentNormal = normalize(float3(-slope.x, normalNoise ? slope.y : -slope.y, 1.0f));
    return ApplyNormalMapCommon(normal, worldPos, texCoord, tangentNormal);
}

float4 SampleAssetTexture(uint index, float2 uv, SamplerState materialSampler, float4 fallback)
{
    if (index >= 512u)
    {
        return fallback;
    }
#ifdef SHADER_VISIBILITY_RESOLVE
    return SampleMaterialGradCommon(LoadMaterialTexture(index), materialSampler, uv, VisibilityUvDx, VisibilityUvDy);
#else
    return SampleMaterialBiasCommon(LoadMaterialTexture(index), materialSampler, uv);
#endif
}

// skip：マテリアルグラフが上書きする値（MaterialGraphOwnedOutputs）。その値のテクスチャ / ノイズは読まない。
//  bit0 = 色（不透明のときだけ。マスクはベースのアルファで切り抜くので読む）、bit1 = 金属度・粗さ、bit2 = AO、bit3 = 発光
// 上書きされる値を計算しないだけなので、結果は skip = 0 と同じ
void ApplyAssetMaterial(AssetMaterialParameters material, float2 uv, SamplerState materialSampler, inout float4 color,
                        inout float metallic, inout float roughness, out float4 emissionAO, uint skip = 0u)
{
    emissionAO = float4(0, 0, 0, 1);
    if (!MGSPEC_ASSET && material.Surface.z < 0.5f)
    {
        // マテリアルアセットを持たないシーン内マテリアル（プリミティブなど）でも、インスペクターの
        // ベースカラーと発光（色 × 強度）は効かせる。以前はここで return していたため、
        // 「Emissive floor」のような発光設定が描画に反映されなかった。既定値（白・発光 0）なら結果は変わらない。
        color *= material.BaseColor;
        emissionAO.rgb = material.Emission.rgb * max(material.Emission.a, 0.0f);
        return;
    }
#ifdef SHADER_VISIBILITY_RESOLVE
    float2 footprint = max(abs(VisibilityUvDx), abs(VisibilityUvDy));
#else
    // 微分は分岐の外で取る（分岐の中で ddx / ddy を使わない）
    float2 footprint = max(abs(ddx(uv)), abs(ddy(uv)));
#endif
    [branch] if ((skip & 1u) == 0u)
    {
        if (MGSPEC_HAS(MGSPEC_COLOR_NOISE) && material.Noise[0].Width != 0)
        {
            color.rgb *= ProceduralTexture::CachedColor(material.Noise[0], uv, footprint);
        }
        color *= material.BaseColor;
    }
    // テクスチャが無い（ビット 0）ときの値は SampleAssetTexture の既定値 1 と同じ
    [branch] if ((skip & 2u) == 0u && MGSPEC_HAS(MGSPEC_METALLIC_TEXTURE))
    {
        float2 metallicRoughness = SampleAssetTexture(material.Textures.x, uv, materialSampler, 1).rg;
        metallic *= metallicRoughness.r;
        roughness *= metallicRoughness.g;
    }
    [branch] if ((skip & 4u) == 0u && MGSPEC_HAS(MGSPEC_AO_TEXTURE))
    {
        float occlusion = SampleAssetTexture(material.Textures.y, uv, materialSampler, 1).r;
        emissionAO.a = lerp(1.0f, occlusion, material.Surface.y);
    }
    [branch] if ((skip & 8u) == 0u)
    {
        const float3 emissiveTexel = MGSPEC_HAS(MGSPEC_EMISSIVE_TEXTURE)
                                         ? SampleAssetTexture(material.Textures.z, uv, materialSampler, 1).rgb
                                         : float3(1, 1, 1);
        emissionAO.rgb = material.Emission.rgb * material.Emission.a * emissiveTexel;
    }
    const uint surface = MGSPEC_SURFACE(material.Textures.w & 3u);
    if (surface == 1u)
    {
#ifndef SHADER_VISIBILITY_RESOLVE
        clip(color.a - material.Surface.w);
#endif
        color.a = 1.0f;
    }
    else if (surface == 0u)
    {
        color.a = 1.0f;
    }
}

// ディファードパスの拡張シェーディングモデルを、影の GBuffer の alpha（8 ビット）に格納する。
// bit 5-7 = モデル、bit 0-4 = 強度。CPU 側では Textures.w の bit 4-6 / 8-15 に詰める。
float EncodeShadingModel(AssetMaterialParameters material, float fallback)
{
    if (material.Surface.z < 0.5f)
    {
        return fallback;
    }
    uint model = (material.Textures.w >> 4u) & 7u;
    uint strength = (material.Textures.w >> 8u) & 255u;
    uint packed = (model << 5u) | ((strength * 31u + 127u) / 255u);
    return packed / 255.0f;
}

bool MaterialHasTemporalAnimation(AssetMaterialParameters material)
{
    return (material.Textures.w & (1u << 26u)) != 0u;
}

float EncodeGBufferBaseColorAlpha(AssetMaterialParameters material, float alpha)
{
    // alpha 0 はカットアウト判定後に書く、時間変化するマテリアルの印。
    return MaterialHasTemporalAnimation(material) ? 0.0f : alpha;
}

float3 ScaleAssetNormal(float3 tangentNormal, AssetMaterialParameters material)
{
    if (material.Surface.z > 0.5f)
    {
        tangentNormal.xy *= material.Surface.x;
    }
    return normalize(tangentNormal);
}
// マテリアルグラフの描画時評価（GPU）。ScaleAssetNormal / LoadMaterialTexture の後に置く
#include "MaterialGraphVM.hlsli"
#endif
