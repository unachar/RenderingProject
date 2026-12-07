#ifndef DISPLACEMENT_DETAIL_HLSLI
#define DISPLACEMENT_DETAIL_HLSLI

// チャンク Plane は、頂点の LOD に依存しない高さ勾配からピクセル法線を作る。
// その他のプリミティブは、頂点法線にピクセル単位の細部を足す。
// 頂点（細分化の格子）は高さマップを頂点間隔のミップで均した形と法線しか持てない。
// ここでは、ピクセルの大きさのミップの勾配から頂点間隔のミップの勾配を引いた「頂点で表せなかった残り」だけを
// 補間済みの頂点法線に足す（二重に傾けない）。近づくほどテクスチャの解像度ぶんまで陰影が細かくなり、
// 遠くでピクセルが頂点間隔より粗くなると残りが 0 になって自然に消える。
// 必要：common.hlsl（ConstantBuffer3D）、MaterialTextureHeap.hlsli、DisplacementHeight.hlsli

// 微細な起伏の強さ（既存の勾配の大きさに対する比）と、勾配が 0 の平坦部で使う最小の勾配（dh/duv）
static const float DisplacementDetailStrength = 0.4f;
static const float DisplacementDetailMinimumSlope = 0.02f;
// 浸食（斜面に沿った溝）：斜面が急なところほど強い。強さは勾配の大きさに対する比
static const float DisplacementGullyStrength = 0.8f;
// 高さマップ自身を高周波に重ねるディテール（自己相似）。倍率は非整数にして、元の地形と周期が揃わないようにする。
// 振幅は倍率の -0.85 乗（フラクタルの Hurst 指数）で、勾配は倍率の 0.15 乗
static const float DisplacementTiledDetailScale = 9.37f;
static const float DisplacementTiledDetailStrength = 0.8f;

// 実行時に調整できる値（C++ の TerrainDetailSettings。GPU 駆動 / メッシュレット / Nanite は b5 のルート定数で渡す）。
// CPU 経路は既定値（DisplacementDetailDefaults）を使う。上の static const が既定値の元
//  Flags：ビット0 = 超解像（fBm / 浸食 / タイリング）、ビット1 = キャビティ、ビット2 = セルフシャドウ
struct DisplacementDetailParams
{
    uint Flags;
    float Fbm;
    float Gully;
    float Tiled;
    float TiledScale;
    float Cavity;
    uint ShadowSteps;
    float ShadowStrength;
    // 超解像が効き始める距離の倍率（1 = ピクセルが波長を解像できる距離＝ナイキスト。2 なら 2 倍遠くから）
    float DistanceScale;
};

DisplacementDetailParams DisplacementDetailDefaults()
{
    DisplacementDetailParams params;
    params.Flags = 7u;
    params.Fbm = DisplacementDetailStrength;
    params.Gully = DisplacementGullyStrength;
    params.Tiled = DisplacementTiledDetailStrength;
    params.TiledScale = DisplacementTiledDetailScale;
    params.Cavity = 1.5f;
    params.ShadowSteps = 12u;
    params.ShadowStrength = 1.0f;
    params.DistanceScale = 1.0f;
    return params;
}

// ---- 浸食（斜面に沿った溝）----
// 斜面の向き（高さの勾配）に直交する方向を位相にして、斜面を下る溝と尾根のしま模様を作る（3 オクターブ）。
// 位相は値ノイズでゆがめて規則性を消す。溝の向きの変化による微分は無視する（法線の細部には影響が小さい）。
// 戻り値は勾配に足す向き（斜面に直交）で、おおよそ 1 のオーダー。オクターブの波長は 4・2・1 テクセルで、
// ピクセルが解像できる帯域だけを足す（DisplacementBandWeight）
float2 DisplacementGullyGradient(float2 uv, float2 textureSize, float2 slope, float rawLod)
{
    const float slopeLength = length(slope);
    if (slopeLength < 1e-5f)
    {
        return float2(0.0f, 0.0f);
    }
    const float2 across = float2(-slope.y, slope.x) / slopeLength;
    const float2 p = uv * (0.5f * min(textureSize.x, textureSize.y));
    float2 gradient = float2(0.0f, 0.0f);
    float amplitude = 1.0f;
    float frequency = 0.5f; // p 空間の周期数（最初の波長は 4 テクセル）
    [unroll] for (uint octave = 0; octave < 3; ++octave)
    {
        // p の 1 は 2 テクセルなので、波長は 2 / frequency テクセル
        const float weight = DisplacementBandWeight(rawLod, 2.0f / frequency);
        const float3 warp = DisplacementValueNoised(p * 0.31f + float2(7.7f, 3.1f) * (float)octave);
        const float phase = 6.2831853f * (dot(p, across) * frequency + 0.8f * warp.x);
        gradient += across * (cos(phase) * amplitude * weight);
        frequency *= 2.0f;
        amplitude *= 0.5f;
    }
    return gradient;
}

// ---- 高さマップ自身のタイリング（自己相似の細部）----
// 高さマップを倍率 K で縮めて重ね、K 倍細かい起伏の勾配を足す。ワールド連続（六角タイリング）のときは
// 繰り返しが目立たない。lod は倍率ぶん（log2 K）粗いミップを使い、遠くで折り返しを起こさない
float2 DisplacementTiledDetailGradient(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 uv,
                                       float2 textureSize, float lod, bool worldContinuous, float mean,
                                       float tiledScale)
{
    const float2 tiledUv = uv * tiledScale + float2(0.37f, 0.61f);
    const float2 delta = exp2(lod) / textureSize;
    const float2 gradient = DisplacementHeightGradientSized(heightMap, heightSampler, tiledUv, delta, lod,
                                                            worldContinuous, mean, false, float2(1.0f, 1.0f));
    // dh/d(tiledUv) → dh/duv は K 倍。高さの振幅は K^-0.85 倍
    return gradient * pow(tiledScale, 0.15f);
}

// テクスチャの解像度を超える細部を、勾配に足す量を返す（enabled = false なら何もしない）。
//  ・解析微分つき fBm（等方な細かい起伏）
//  ・浸食の溝（erosionWeight > 0 のとき。急斜面）
//  ・高さマップ自身の高周波タイリング
// 以前は全体を 1 つの拡大度（1 ピクセル = 1 テクセルで 0、1/4 テクセルで 1）で薄めていたため、ピクセルが解像できる
// 帯域もかなり近づくまで弱かった。ここでは帯域ごとに、その波長をピクセルが解像できる距離（ナイキスト）から足す
float2 DisplacementSuperResolution(DISPLACEMENT_HEIGHT_TEXTURE heightMap, SamplerState heightSampler, float2 heightUv,
                                   float2 textureSize, float2 gradient, bool enabled, bool worldContinuous,
                                   float mean, float rawLod, float minLod, float maxLod, float erosionWeight,
                                   DisplacementDetailParams config)
{
    // いちばん長い波長（浸食の 4 テクセル）も解像できない遠景では何もしない
    // 帯域の判定だけ、ピクセルを DistanceScale 倍細かいとみなす（遠くから効かせる）。
    // 1 より大きいとナイキストを超えるので、遠景で細部がちらつくことがある（タイリングのミップは rawLod のまま）
    const float bandLod = rawLod - log2(max(config.DistanceScale, 1.0f));
    if (!enabled || DisplacementBandWeight(bandLod, 4.0f) <= 0.0f)
    {
        return float2(0.0f, 0.0f);
    }
    const float baseSlope = max(length(gradient), DisplacementDetailMinimumSlope);
    float2 extra = DisplacementDetailGradient(heightUv, textureSize, bandLod) * (config.Fbm * baseSlope);
    if (erosionWeight > 0.0f)
    {
        extra += DisplacementGullyGradient(heightUv, textureSize, gradient, bandLod) *
                 (config.Gully * erosionWeight * baseSlope);
    }
    // タイリングは倍率ぶん粗いミップで読むので、ピクセルが解像できない帯域はミップが落とす（折り返さない）。
    // 高さマップに無い帯域（波長 2 テクセル未満）が解像できるところから足す
    const float tiledWeight = DisplacementBandWeight(bandLod, 2.0f);
    if (tiledWeight > 0.0f)
    {
        const float tiledLod = clamp(rawLod + log2(config.TiledScale), minLod, maxLod);
        extra += DisplacementTiledDetailGradient(heightMap, heightSampler, heightUv, textureSize, tiledLod,
                                                 worldContinuous, mean, config.TiledScale) *
                 (config.Tiled * tiledWeight);
    }
    return extra;
}

// detail0 / detail1：common.hlsl の DisplacementDetail0 / 1 と同じ意味。GPU 駆動（インスタンスごとに値が違う）は
// ここへ直接渡す。CPU 経路は末尾のラッパーが ConstantBuffer3D の値を渡す
float3 ApplyDisplacementDetailNormalParams(float3 normal, float3 dpdx, float3 dpdy, float2 uv, float2 duvdx, float2 duvdy,
                                           SamplerState heightSampler, float4 detail0, float4 detail1,
                                           float4x4 objectWorld, DisplacementDetailParams config)
{
    if (detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f || detail1.z <= 0.0f)
    {
        return normal;
    }
    Texture2D heightMap = LoadMaterialTexture((uint)detail0.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float minLod = clamp(detail1.w, 0.0f, maxLod); // ストリーミングで読み込み済みのミップ
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    const float fineLod = clamp(0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f)),
                                minLod, maxLod);
    const float2 heightUv = uv + detail0.zw;
    // 拡大度：1 ピクセルが 1 テクセルより小さい（読み込み済みの最も細かいミップより細かい）ほど 1 に近づく。
    // 0 → 2 オクターブ（4 倍拡大）で 0 から 1 へ。このとき Catmull-Rom で勾配を滑らかにし、
    // 高さマップに無い微細な起伏（解析微分つき fBm）を勾配へ足す
    const float rawLod = 0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f));
    const bool superResolution = (config.Flags & 1u) != 0u;
    // 双三次補間は 1 テクセルより拡大する近景のみに限定し、縮小領域での無駄な 5 タップ補間を省く。
    const bool cubic = rawLod < minLod;
    const float2 fineDelta = exp2(fineLod) / size * (cubic ? 0.5f : 1.0f);
    const float2 mipSize = max(floor(size / exp2(floor(fineLod))), float2(1.0f, 1.0f));
    // Plane のパラメーターは (幅, 奥行き, 強さ, 読み込み済みミップ)。
    if (detail1.x > 0.0f)
    {
        const float mean = heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), maxLod).r;
        float2 gradient = DisplacementHeightGradientSized(heightMap, heightSampler, heightUv, fineDelta, fineLod, true,
                                                          mean, cubic, mipSize);
        // 急斜面（約 8° から 40°）ほど浸食の溝を強くする。勾配はローカルの dh/dx（高さ / 長さ）に直す
        const float steepness = length(gradient * detail0.y / float2(detail1.x, detail1.y));
        gradient += DisplacementSuperResolution(heightMap, heightSampler, heightUv, size, gradient, superResolution,
                                                true, mean, rawLod, minLod, maxLod, smoothstep(0.15f, 0.8f, steepness),
                                                config);
        const float2 slope = gradient * detail0.y;
        // Plane の +U は -X、+V は +Z。変位を含む接線を変換して非等方スケールにも対応する。
        const float3 tangentU = mul(float3(-detail1.x, slope.x, 0.0f), (float3x3)objectWorld);
        const float3 tangentV = mul(float3(0.0f, slope.y, detail1.y), (float3x3)objectWorld);
        float3 planeNormal = cross(tangentU, tangentV);
        // 鏡像変換や既に反転された入力法線でも、元の面と同じ側を向ける。
        const float3 restNormal = cross(objectWorld[2].xyz, objectWorld[0].xyz);
        if (dot(restNormal, normal) < 0.0f)
        {
            planeNormal = -planeNormal;
        }
        const float3 baseNormal = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
        planeNormal = SafeNormalizeCommon(planeNormal, baseNormal);
        return SafeNormalizeCommon(lerp(baseNormal, planeNormal, detail1.z), baseNormal);
    }
    // 頂点の間隔（UV）に相当するミップ。VertexDeformationCS の DisplacedNormal と同じ決め方
    const float vertexStep = max(detail1.y, 1e-7f);
    const float coarseLod = clamp(log2(max(vertexStep * max(size.x, size.y), 1.0f)), minLod, maxLod);
    // ピクセルが頂点間隔より粗い（遠景）なら頂点法線で十分。境目は 1 ミップかけて薄くする
    const float fade = saturate(coarseLod - fineLod);
    if (fade <= 0.0f)
    {
        return normal;
    }
    const float2 coarseDelta = max(1.0f / size, float2(vertexStep, vertexStep));
    float2 fine = DisplacementHeightGradient(heightMap, heightSampler, heightUv, fineDelta, fineLod, false, 0.5f,
                                             cubic);
    fine += DisplacementSuperResolution(heightMap, heightSampler, heightUv, size, fine, superResolution, false, 0.5f,
                                        rawLod, minLod, maxLod, 0.0f, config);
    const float2 coarse = DisplacementHeightGradient(heightMap, heightSampler, heightUv, coarseDelta, coarseLod,
                                                     false, 0.5f);
    // 高さはローカルの長さ。ワールドの拡大率（体積の 3 乗根）で近似して合わせる
    const float worldScale = pow(max(abs(determinant((float3x3)objectWorld)), 1e-12f), 1.0f / 3.0f);
    const float2 dhduv = (fine - coarse) * (detail0.y * worldScale * detail1.z * fade);
    const float dhdx = dhduv.x * duvdx.x + dhduv.y * duvdx.y;
    const float dhdy = dhduv.x * duvdy.x + dhduv.y * duvdy.y;
    // Mikkelsen の surface gradient（接線不要、UV の鏡像にも対応）
    const float3 n = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
    const float3 r1 = cross(dpdy, n);
    const float3 r2 = cross(n, dpdx);
    const float det = dot(dpdx, r1);
    if (!(abs(det) > 1e-20f))
    {
        return normal;
    }
    const float3 result = n - (dhdx * r1 + dhdy * r2) / det;
    return dot(result, result) > 1e-12f ? normalize(result) : n;
}

// ---- 近接の細部の遮蔽（チャンク Plane 用。近いときだけ効く）----
//  ・マイクロキャビティ：高さの 5 点ラプラシアン（中心が周囲より低い = 谷）から、谷を暗くする AO を求める。
//    勾配用に読む高さと同じ点なので追加コストはほぼ無い
//  ・セルフシャドウ：ピクセルから主光源の方向へ高さマップをたどり、手前の尾根による遮蔽を求める。
//    頂点（テッセレーション）とシャドウマップが表せない、テクセル規模の影を足す。
//    1 ステップは 2 テクセル。遮蔽は柔らかく（距離が遠いほど弱く）して、1 テクセルの段差でちらつかせない
// 高さは頂点の変位と同じ式（六角タイリング）で読むので、形と食い違わない。
// 戻り値：x = AO（1 = 影響なし）、y = セルフシャドウの可視率（1 = 遮蔽なし）

float2 DisplacementPlaneOcclusion(float2 uv, float2 duvdx, float2 duvdy, SamplerState heightSampler, float4 detail0,
                                  float4 detail1, float4x4 objectWorld, float3 lightDirection, bool hasLight,
                                  DisplacementDetailParams config)
{
    float2 result = float2(1.0f, 1.0f);
    if ((config.Flags & 6u) == 0u || detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f || detail1.x <= 0.0f || detail1.y <= 0.0f)
    {
        return result;
    }
    Texture2D heightMap = LoadMaterialTexture((uint)detail0.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float minLod = clamp(detail1.w, 0.0f, maxLod);
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    const float rawLod = 0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f));
    // 1 ピクセルが 1 テクセル以下で最大、2 テクセルを超えると 0（遠景では何もしない）
    const float weight = saturate(minLod + 2.0f - rawLod);
    if (weight <= 0.0f)
    {
        return result;
    }
    const float lod = clamp(rawLod, minLod, maxLod);
    const float2 heightUv = uv + detail0.zw;
    const float2 texelUv = exp2(lod) / size;
    const float2 texelLocal = float2(detail1.x, detail1.y) * texelUv; // 1 テクセルのローカル長（Plane の幅 / 奥行き）
    const float meanTexel = max(0.5f * (texelLocal.x + texelLocal.y), 1e-6f);
    const float mean = DisplacementHeightMean(heightMap, heightSampler);
    const float scale = detail0.y; // 高さの倍率（ローカル）
    const float h0 = SampleDisplacementHeight(heightMap, heightSampler, heightUv, lod, true, mean, false);

    // マイクロキャビティ（谷 = 周囲の平均より低い）
    const float hu0 = SampleDisplacementHeight(heightMap, heightSampler, heightUv - float2(texelUv.x, 0), lod, true, mean, false);
    const float hu1 = SampleDisplacementHeight(heightMap, heightSampler, heightUv + float2(texelUv.x, 0), lod, true, mean, false);
    const float hv0 = SampleDisplacementHeight(heightMap, heightSampler, heightUv - float2(0, texelUv.y), lod, true, mean, false);
    const float hv1 = SampleDisplacementHeight(heightMap, heightSampler, heightUv + float2(0, texelUv.y), lod, true, mean, false);
    const float concavity = max((hu0 + hu1 + hv0 + hv1) * 0.25f - h0, 0.0f) * abs(scale) / meanTexel;
    if ((config.Flags & 2u) != 0u)
    {
        result.x = lerp(1.0f, 1.0f - saturate(concavity * config.Cavity), weight);
    }

    // セルフシャドウ
    if (!hasLight || (config.Flags & 4u) == 0u)
    {
        return result;
    }
    // ワールドの光の向きをオブジェクト空間へ（行ベクトル規約：world = local.x * r0 + local.y * r1 + local.z * r2）
    const float3 r0 = objectWorld[0].xyz;
    const float3 r1 = objectWorld[1].xyz;
    const float3 r2 = objectWorld[2].xyz;
    const float determinantValue = dot(r0, cross(r1, r2));
    if (!(abs(determinantValue) > 1e-12f))
    {
        return result;
    }
    float3 localLight = float3(dot(lightDirection, cross(r1, r2)), dot(lightDirection, cross(r2, r0)),
                               dot(lightDirection, cross(r0, r1))) / determinantValue;
    localLight = localLight / max(length(localLight), 1e-8f);
    // 光が寝すぎている（地平線すれすれ）か下向きなら、ここでは扱わない（N·L とシャドウマップに任せる）
    if (localLight.y * sign(scale) < 0.05f)
    {
        return result;
    }
    const float riseSign = sign(scale);
    // Plane の UV は u = 0.5 - x / 幅、v = 0.5 + z / 奥行き
    const float2 uvPerLength = float2(-localLight.x / detail1.x, localLight.z / detail1.y);
    const float stepLength = 2.0f * meanTexel;
    const float softness = 2.0f * meanTexel;
    const float bias = 0.35f * meanTexel;
    const float maximumRise = max((1.25f - h0) * abs(scale), 0.0f);
    float shadow = 0.0f;
    const uint shadowSteps = clamp(config.ShadowSteps, 1u, 32u);
    [loop] for (uint index = 1; index <= shadowSteps; ++index)
    {
        const float travel = stepLength * (float)index;
        const float rayRise = localLight.y * riseSign * travel;
        if (rayRise > maximumRise)
        {
            break; // これ以上は、どの高さの尾根にも届かない
        }
        const float sampleHeight = SampleDisplacementHeight(heightMap, heightSampler, heightUv + uvPerLength * travel, lod, true,
                                                            mean, false);
        const float terrainRise = (sampleHeight - h0) * abs(scale);
        // 遠い遮蔽ほど弱く（ヒット点に近い遮蔽物ほど濃い影）
        const float fade = 1.0f - 0.6f * (float)index / (float)shadowSteps;
        shadow = max(shadow, saturate((terrainRise - rayRise - bias) / softness) * fade);
        // 以降のステップの寄与は最大でも次の fade（単調に減る）。それ以上の影があれば結果は変わらないので打ち切る
        if (shadow >= 1.0f - 0.6f * (float)(index + 1u) / (float)shadowSteps)
        {
            break;
        }
    }
    result.y = lerp(1.0f, 1.0f - saturate(shadow * config.ShadowStrength), weight);
    return result;
}

// ---- 超解像のリアルタイム計算（マテリアルグラフの式をピクセルで評価する）----
// 高さマップは、Displacement に繋いだ式をベイク解像度で焼いたもの。テクセルより細かい起伏は失われているので、
// ピクセルがテクセルより細かくなる帯域では、合成の細部（fBm など）の代わりに式そのものを評価して本物の勾配を使う。
// 式は焼いたときと同じ入力（UV 平面。MaterialGraphGpuCS の PlanePoint）で評価し、高さマップと同じ六角タイリング
// （セルごとのアフィン変換と重み）を通すので、低い周波数では高さマップ・頂点の形と一致する。
// 1 セルあたり 3 回（中心と u・v 方向の前進差分）評価する。重みが 0 のセルは評価しない。
// VM のインタープリターが使えるシェーダー（マテリアルごとの専用シェーダーでないもの）だけで有効
#if defined(MATERIAL_GRAPH_VM_INCLUDED) && !defined(MG_SPECIALIZED_PROGRAM_FILE) && !defined(MG_VM_STANDALONE)
#define DISPLACEMENT_REALTIME_DETAIL 1
#include "NeuralDisplacement.hlsli"

// 式の値（0〜1。ベイクの 16 ビット UNORM と同じ範囲）。programSlot はテクスチャ表の番号 + 1
float DisplacementRealtimeTap(uint programSlot, float2 uv, SamplerState materialSampler)
{
    MaterialGraphVmInput input;
    input.FaceSign = 1;
    input.DepthSeparation = 1e20f;
    input.MatterProperties = 0;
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
    const float height = EvaluateMaterialGraphVmInterpreter(programSlot, input, materialSampler).BaseColor.x;
    return isfinite(height) ? saturate(height) : 0.0f;
}

// 六角タイリングした高さの UV 勾配（dh/duv）。step はピクセルの大きさ（UV）で、差分がピクセルより細かい起伏を拾わない
float2 DisplacementRealtimeGradient(uint programSlot, float2 uv, DisplacementHexState state, float step,
                                    SamplerState materialSampler, bool neuralGradient)
{
    float4 weights[NEURAL_DISPLACEMENT_SIDE];
    bool useNetwork = false;
    if (neuralGradient && step >= NEURAL_DISPLACEMENT_STEP_MIN && step <= NEURAL_DISPLACEMENT_STEP_MAX)
    {
        Texture2D program = LoadMaterialTexture(programSlot - 1u);
        const float4 header = program.Load(int3(0, MG_VM_ROW, 0));
        const uint end = (uint)header.z;
        useNetwork = ((uint)header.w & NEURAL_DISPLACEMENT_FLAG) != 0u &&
                     end <= MG_VM_MAX_TEXELS - NEURAL_DISPLACEMENT_SIDE;
        if (useNetwork)
        {
            [unroll] for (uint row = 0; row < NEURAL_DISPLACEMENT_SIDE; ++row)
            {
                weights[row] = program.Load(int3(end + row, MG_VM_ROW, 0));
            }
        }
    }
    float2 gradient = float2(0.0f, 0.0f);
    [unroll] for (uint index = 0; index < 3u; ++index)
    {
        const float weight = index == 0u ? state.SharpWeights.x : index == 1u ? state.SharpWeights.y : state.SharpWeights.z;
        const int2 cell = index == 0u ? state.Cell1 : index == 1u ? state.Cell2 : state.Cell3;
        [branch] if (weight > 0.0f)
        {
            float2 origin;
            float2 basisU;
            float2 basisV;
            DisplacementCellBasis(uv, cell, origin, basisU, basisV);
            // 高さマップの折り返し（WRAP）と同じく 0〜1 へ。差分の 3 点は同じだけずらすので、間で値が飛ばない
            origin -= floor(origin);
            float2 sampleGradient;
            [branch] if (useNetwork && all(origin + step <= 1.0f))
            {
                sampleGradient = EvaluateNeuralDisplacement(weights, origin, step);
            }
            else
            {
                const float h0 = DisplacementRealtimeTap(programSlot, origin, materialSampler);
                const float hu = DisplacementRealtimeTap(programSlot, origin + float2(step, 0.0f), materialSampler);
                const float hv = DisplacementRealtimeTap(programSlot, origin + float2(0.0f, step), materialSampler);
                sampleGradient = float2(hu - h0, hv - h0) / step;
            }
            // サンプル座標 = basisU * local.x + basisV * local.y + offset（local = uv - セル中心）なので、連鎖律で UV へ戻す
            gradient += weight * float2(dot(sampleGradient, basisU), dot(sampleGradient, basisV));
        }
    }
    // SampleDisplacementHeightFromState と同じゲイン（重みの和の補正）
    const float3 sharp = state.SharpWeights;
    const float invNorm = rsqrt(max(dot(sharp, sharp), 0.36f));
    return gradient * lerp(1.0f, min(invNorm, 1.25f), 0.60f);
}
#endif

// チャンク Plane 用：法線・マイクロキャビティ AO・高さセルフシャドウを 1 回のパスに統合する。
// GetDimensions / DisplacementHeightMean を 1 回だけ評価し、非 Catmull-Rom 領域では隣接 4 点のサンプルを共用する。
// realtimeProgram：超解像のリアルタイム計算に使う式のプログラム（テクスチャ表の番号 + 1。0 = 使わない）
float3 EvaluateDisplacementPlaneSurface(float3 normal, float2 uv, float2 duvdx, float2 duvdy,
                                        SamplerState heightSampler, float4 detail0, float4 detail1,
                                        float4x4 objectWorld, float3 lightDirection, bool hasLight,
                                        DisplacementDetailParams config, uint realtimeProgram, out float2 occlusion)
{
    occlusion = float2(1.0f, 1.0f);
    if (detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f || detail1.x <= 0.0f || detail1.y <= 0.0f)
    {
        return normal;
    }

    Texture2D heightMap = LoadMaterialTexture((uint)detail0.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float minLod = clamp(detail1.w, 0.0f, maxLod);
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    const float rawLod = 0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f));
    const float fineLod = clamp(rawLod, minLod, maxLod);
    const float2 heightUv = uv + detail0.zw;
    const float mean = heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), maxLod).r;

    const bool superResolution = (config.Flags & 1u) != 0u;
    // 双三次補間は 1 テクセルより拡大する近景のみに限定し、中・遠景での余分な 5 タップ補間を省く。
    const bool cubic = rawLod < minLod;
    const float2 texelUv = exp2(fineLod) / size;
    const float2 fineDelta = texelUv * (cubic ? 0.5f : 1.0f);
    const float2 mipSize = max(floor(size / exp2(floor(fineLod))), float2(1.0f, 1.0f));
    const DisplacementHexState centerState = DisplacementEvaluateHex(heightUv);

    float hu0 = 0.0f;
    float hu1 = 0.0f;
    float hv0 = 0.0f;
    float hv1 = 0.0f;
    float2 gradient = float2(0.0f, 0.0f);

    if (detail1.z > 0.0f)
    {
        SampleDisplacementNeighborsSized(heightMap, heightSampler, heightUv, fineDelta, fineLod, true, mean, cubic,
                                         mipSize, centerState, true, hu0, hu1, hv0, hv1);
        gradient = float2(hu1 - hu0, hv1 - hv0) / (2.0f * fineDelta);
    }

    // 先に法線を確定させ、主光源に対して背面となる斜面では 12 ステップのセルフシャドウ走査を完全に省く。
    float3 finalNormal = normal;
    if (detail1.z > 0.0f)
    {
        const float steepness = length(gradient * detail0.y / float2(detail1.x, detail1.y));
        // 超解像のリアルタイム計算：テクスチャに無い帯域（波長 2 テクセル未満）が解像できるところでは、
        // 式を評価した本物の勾配へ置き換え、その分だけ合成の細部を弱める（二重に足さない）
        float realtimeWeight = 0.0f;
#ifdef DISPLACEMENT_REALTIME_DETAIL
        [branch] if (superResolution && realtimeProgram != 0u)
        {
            const float bandLod = rawLod - log2(max(config.DistanceScale, 1.0f));
            realtimeWeight = DisplacementBandWeight(bandLod, 2.0f);
            [branch] if (realtimeWeight > 0.0f)
            {
                // 差分の間隔はピクセルの大きさ（UV）。テクセルより細かく、ピクセルより細かい起伏は拾わない
                const float pixelUv = max(exp2(rawLod) / max(size.x, size.y), 1e-7f);
                const float2 realtimeGradient =
                    DisplacementRealtimeGradient(realtimeProgram, heightUv, centerState, pixelUv, heightSampler,
                                                 (config.Flags & 8u) != 0u);
                gradient = lerp(gradient, realtimeGradient, realtimeWeight);
            }
        }
#endif
        gradient += DisplacementSuperResolution(heightMap, heightSampler, heightUv, size, gradient, superResolution,
                                                true, mean, rawLod, minLod, maxLod, smoothstep(0.15f, 0.8f, steepness),
                                                config) * (1.0f - realtimeWeight);
        const float2 slope = gradient * detail0.y;
        const float3 tangentU = mul(float3(-detail1.x, slope.x, 0.0f), (float3x3)objectWorld);
        const float3 tangentV = mul(float3(0.0f, slope.y, detail1.y), (float3x3)objectWorld);
        float3 planeNormal = cross(tangentU, tangentV);
        const float3 restNormal = cross(objectWorld[2].xyz, objectWorld[0].xyz);
        if (dot(restNormal, normal) < 0.0f)
        {
            planeNormal = -planeNormal;
        }
        const float3 baseNormal = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
        planeNormal = SafeNormalizeCommon(planeNormal, baseNormal);
        finalNormal = SafeNormalizeCommon(lerp(baseNormal, planeNormal, detail1.z), baseNormal);
    }

    const float occlusionWeight = (config.Flags & 6u) != 0u ? saturate(minLod + 2.0f - rawLod) : 0.0f;
    if (occlusionWeight > 0.0f)
    {
        const bool computeCavity = (config.Flags & 2u) != 0u;
        const bool computeSelfShadow = hasLight && (config.Flags & 4u) != 0u && dot(finalNormal, lightDirection) > 0.0f;
        if (computeCavity || computeSelfShadow)
        {
            const float2 texelLocal = float2(detail1.x, detail1.y) * texelUv;
            const float meanTexel = max(0.5f * (texelLocal.x + texelLocal.y), 1e-6f);
            const float scale = detail0.y;
            const float h0 = SampleDisplacementHeightFromState(heightMap, heightSampler, heightUv, fineLod, mean, false,
                                                               mipSize, centerState);
            if (computeCavity)
            {
                float neighborAvg;
                float stepCompensation = 1.0f;
                if (detail1.z > 0.0f)
                {
                    // 勾配計算で既に取得済みの隣接 4 点を共用し、追加の 4 サンプルを省く。
                    // Catmull-Rom 領域は 0.5 テクセル幅のためラプラシアン係数を補正する。
                    neighborAvg = (hu0 + hu1 + hv0 + hv1) * 0.25f;
                    stepCompensation = cubic ? 2.5f : 1.0f;
                }
                else
                {
                    float cu0;
                    float cu1;
                    float cv0;
                    float cv1;
                    SampleDisplacementNeighborsSized(heightMap, heightSampler, heightUv, texelUv, fineLod, true, mean,
                                                     false, mipSize, centerState, true, cu0, cu1, cv0, cv1);
                    neighborAvg = (cu0 + cu1 + cv0 + cv1) * 0.25f;
                }
                const float concavity = max(neighborAvg - h0, 0.0f) * stepCompensation * abs(scale) / meanTexel;
                occlusion.x = lerp(1.0f, 1.0f - saturate(concavity * config.Cavity), occlusionWeight);
            }

            if (computeSelfShadow)
            {
                const float3 r0 = objectWorld[0].xyz;
                const float3 r1 = objectWorld[1].xyz;
                const float3 r2 = objectWorld[2].xyz;
                const float determinantValue = dot(r0, cross(r1, r2));
                if (abs(determinantValue) > 1e-12f)
                {
                    float3 localLight = float3(dot(lightDirection, cross(r1, r2)), dot(lightDirection, cross(r2, r0)),
                                               dot(lightDirection, cross(r0, r1))) /
                                        determinantValue;
                    localLight = localLight / max(length(localLight), 1e-8f);
                    const float riseSign = sign(scale);
                    if (localLight.y * riseSign >= 0.05f)
                    {
                        const float2 uvPerLength = float2(-localLight.x / detail1.x, localLight.z / detail1.y);
                        const float stepLength = 2.0f * meanTexel;
                        const float softness = 2.0f * meanTexel;
                        const float bias = 0.35f * meanTexel;
                        const float maximumRise = max((1.25f - h0) * abs(scale), 0.0f);
                        float shadow = 0.0f;
                        const uint maxShadowSteps = clamp(config.ShadowSteps, 1u, 32u);
                        // 遠ざかりフェードする中景では重みに応じてステップ数を減らし、ピクセル負荷を抑える。
                        const uint shadowSteps =
                            max(1u, min(maxShadowSteps, (uint)ceil((float)maxShadowSteps * occlusionWeight)));

                        const float maxRayUv = length(uvPerLength) * (stepLength * (float)shadowSteps);
                        float2 rayOrigin;
                        float2 rayBasisU;
                        float2 rayBasisV;
                        const bool singleCellRay = DisplacementTryGetSingleCellBasis(
                            centerState, heightUv, maxRayUv, rayOrigin, rayBasisU, rayBasisV);
                        const float2 rayUvStep = uvPerLength * stepLength;
                        const float2 raySampleStep = rayBasisU * rayUvStep.x + rayBasisV * rayUvStep.y;

                        [loop] for (uint index = 1u; index <= shadowSteps; ++index)
                        {
                            const float travel = stepLength * (float)index;
                            const float rayRise = localLight.y * riseSign * travel;
                            if (rayRise > maximumRise)
                            {
                                break;
                            }
                            float sampleHeight;
                            if (singleCellRay)
                            {
                                sampleHeight = heightMap.SampleLevel(heightSampler,
                                                                     rayOrigin + raySampleStep * (float)index, fineLod)
                                                   .r;
                            }
                            else
                            {
                                sampleHeight = SampleDisplacementHeightSized(
                                    heightMap, heightSampler, heightUv + rayUvStep * (float)index, fineLod, true, mean,
                                    false, mipSize);
                            }
                            const float terrainRise = (sampleHeight - h0) * abs(scale);
                            const float fade = 1.0f - 0.6f * (float)index / (float)maxShadowSteps;
                            shadow = max(shadow, saturate((terrainRise - rayRise - bias) / softness) * fade);
                            if (shadow >= 1.0f - 0.6f * (float)(index + 1u) / (float)maxShadowSteps)
                            {
                                break;
                            }
                        }
                        occlusion.y = lerp(1.0f, 1.0f - saturate(shadow * config.ShadowStrength), occlusionWeight);
                    }
                }
            }
        }
    }

    return finalNormal;
}

// ---- 影・AO・反射レイの始点（チャンク / 非チャンク Plane 共用）----
// 画面の面（細分化した頂点の区分線形の面）は、凸部（尾根・山頂）で本来の高さ場より低くなる。一方ピクセル法線は
// 高さ場の向きなので、面の上から影 / AO レイを飛ばすと、法線は光を向いているのに自分の面や隣の面に当たり、
// 三角形の形をした暗い影やモアレが出る（シャドウ ターミネーター問題。面の大きさに比例するので拡大時・遠景でも見える）。
// ピクセルの法線が表している本来の高さ場の点は、視線上で面より手前にある。そこまでの距離（ワールドの長さ）を返し、
// ライティング側（GBuffer 法線の a。POM と同じ規約で -距離）はその点からレイを飛ばす。
// 凹部（面が高さ場より上）は 0：面の下からは飛ばさない（隣の面による遮蔽は本来の地形でも起きる）
float DisplacementPlaneRayLift(float2 uv, float2 duvdx, float2 duvdy, SamplerState heightSampler, float4 detail0,
                               float4 detail1, float4x4 objectWorld, float3 worldPos, float3 cameraPos,
                               bool worldContinuous = true, float localBaseHeight = 0.0f)
{
    if (detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f)
    {
        return 0.0f;
    }
    // ワールド → オブジェクト空間の高さ（行ベクトル規約：world = local.x * r0 + local.y * r1 + local.z * r2 + r3）
    const float3 r0 = objectWorld[0].xyz;
    const float3 r1 = objectWorld[1].xyz;
    const float3 r2 = objectWorld[2].xyz;
    const float3 r3 = objectWorld[3].xyz;
    const float3 planeAxis = cross(r2, r0); // 元の面（Plane の +Y 面）のワールド法線方向（正規化前）
    // dot(world - r3, planeAxis) = local.y * dot(r1, planeAxis) なので、これで割るとローカルの高さになる
    const float determinantValue = dot(r1, planeAxis);
    if (!(abs(determinantValue) > 1e-12f))
    {
        return 0.0f;
    }
    const float surfaceHeight = dot(worldPos - r3, planeAxis) / determinantValue - localBaseHeight;

    // 頂点の変位 CS（BLAS）と同じ式で高さ場を評価する。
    Texture2D heightMap = LoadMaterialTexture((uint)detail0.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float minLod = clamp(detail1.w, 0.0f, maxLod);
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    const float rawLod = 0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f));
    const float fineLod = clamp(rawLod, minLod, maxLod);
    const float2 heightUv = uv + detail0.zw;
    float fieldHeight = 0.0f;
    if (worldContinuous)
    {
        const float mean = heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), maxLod).r;
        const float fineHeight = SampleDisplacementHeight(heightMap, heightSampler, heightUv, fineLod, true, mean);
        fieldHeight = detail0.y * fineHeight;
    }
    else
    {
        // 非チャンク BLAS は mip 0 で頂点変位しているため、中・遠景で fineLod が粗くても
        // BLAS の山頂を越えられるよう mip 0 と fineLod の高い側を採用する。
        const float heightMip0 = heightMap.SampleLevel(heightSampler, heightUv, 0.0f).r;
        const float heightFine = heightMap.SampleLevel(heightSampler, heightUv, fineLod).r;
        fieldHeight = max(detail0.y * heightMip0, detail0.y * heightFine);
    }
    const float lift = fieldHeight - surfaceHeight; // オブジェクト空間の高さの差（+ = 高さ場が面より上）
    if (!(lift > 0.0f))
    {
        return 0.0f;
    }

    // 面の法線方向にワールドで lift * (r1・n) 持ち上がる点を、視線（カメラ向き）上でたどる距離に直す
    const float3 axis = normalize(planeAxis);
    const float rise = lift * dot(r1, axis);
    const float3 toCamera = normalize(cameraPos - worldPos);
    const float facing = dot(toCamera, axis) * sign(rise);
    if (!(facing > 0.0f))
    {
        return 0.0f; // 裏側から見ている
    }
    // 視線が面とほぼ平行なときに距離が発散しないよう、POM（AssetParallaxRayDistance）と同じく 0.1 で抑える
    return abs(rise) / max(facing, 0.1f);
}


// GPU 駆動のルートシグネチャは ConstantBuffer3D の DisplacementDetail0 / 1 を持たない（インスタンスごとの値を渡す）
#ifndef SHADER_GPU_DRIVEN
float3 ApplyDisplacementDetailNormal(float3 normal, float3 dpdx, float3 dpdy, float2 uv, float2 duvdx, float2 duvdy,
                                     SamplerState heightSampler)
{
    return ApplyDisplacementDetailNormalParams(normal, dpdx, dpdy, uv, duvdx, duvdy, heightSampler, DisplacementDetail0,
                                               DisplacementDetail1, World, DisplacementDetailDefaults());
}
#endif

#endif
