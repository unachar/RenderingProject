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
    params.DistanceScale = 4.0f;
    return params;
}

// 斜めに見る斜面でテクセルが横長に引き伸ばされる場合でも、短軸側の拡大を検知して
// Catmull-Rom や超解像を効かせる。極端な水平線でのちらつきを防ぐため、長軸との差は最大 2 ミップに抑える。
float ComputeDisplacementDetailLod(float2 footprintX, float2 footprintY, out float majorLod)
{
    const float lengthSqX = dot(footprintX, footprintX);
    const float lengthSqY = dot(footprintY, footprintY);
    const float majorSq = max(lengthSqX, lengthSqY);
    const float minorSq = min(lengthSqX, lengthSqY);
    majorLod = 0.5f * log2(max(majorSq, 1e-8f));
    const float minorLod = 0.5f * log2(max(minorSq, 1e-8f));
    return max(minorLod, majorLod - 2.0f);
}

// Flags の上位 16 ビットに格納された内部解像度スケールを復元する（未設定の CPU 経路は 1.0）。
float DisplacementResolutionScale(DisplacementDetailParams config)
{
    const uint packedScale = config.Flags >> 16u;
    if (packedScale == 0u)
    {
        return 1.0f;
    }
    return clamp((float)packedScale / 65535.0f, 0.25f, 1.0f);
}

// 内部解像度のフットプリントから表示画素基準のテクセル LOD を求める。
float DisplacementDisplayDetailLod(float detailLod, DisplacementDetailParams config)
{
    return detailLod + log2(DisplacementResolutionScale(config));
}

// 表示解像度基準の短軸・長軸 LOD からリアルタイム評価・Catmull-Rom 判定用の LOD を求める。
// 急斜面で平坦 UV の短軸だけが極端に縮む場合に遠景で誤発火・エイリアスしないよう、長軸との差は最大 1 ミップに抑える。
float DisplacementRealtimeLod(float displayDetailLod, float displayRawLod)
{
    return max(displayDetailLod, displayRawLod - 1.0f);
}

// 高さを読むミップ（fineLod。長軸基準）のテクセルが、短軸方向で画素より大きく引き伸ばされているか。
// 急斜面や斜めから見た面では、長軸は縮小でも短軸は数倍に拡大される。バイリニアの勾配はテクセル内で一定なので、
// 拡大された方向にテクセル単位のブロック状の段差（法線・陰影のジャギー）が見える。そのときは Catmull-Rom にする。
// detailLod / fineLod はどちらも内部解像度基準なので、表示解像度の倍率に依らない。
bool DisplacementTexelMagnified(float detailLod, float fineLod)
{
    return detailLod < fineLod - 0.5f;
}

// ベイク済み高さマップが既に表示画素以上の解像度を持つ中遠景（realtimeLod >= minLod）では
// 式のリアルタイム再評価を行わず、表示画素がテクセル未満へ拡大する近景だけ滑らかに切り替える。
float DisplacementRealtimeWeight(float realtimeLod, float minLod, bool superResolution, uint realtimeProgram)
{
    if (!superResolution || realtimeProgram == 0u)
    {
        return 0.0f;
    }
    return saturate(minLod - realtimeLod);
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
                                   float mean, float rawLod, float detailLod, float minLod, float maxLod,
                                   float erosionWeight, DisplacementDetailParams config)
{
    // いちばん長い波長（浸食の 4 テクセル）も解像できない遠景では何もしない。
    // 帯域の判定は表示解像度基準の LOD と距離倍率を使い、中近景から自然に細部へ移行する
    // （タイリングのミップは長軸の rawLod を使って折り返しを防ぐ）。
    const float displayDetailLod = DisplacementDisplayDetailLod(detailLod, config);
    const float bandLod = displayDetailLod - log2(max(config.DistanceScale, 1.0f));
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
    float rawLod = 0.0f;
    const float detailLod = ComputeDisplacementDetailLod(footprintX, footprintY, rawLod);
    const float fineLod = clamp(rawLod, minLod, maxLod);
    const float2 heightUv = uv + detail0.zw;
    const float displayDetailLod = DisplacementDisplayDetailLod(detailLod, config);
    const float displayRawLod = DisplacementDisplayDetailLod(rawLod, config);
    const float realtimeLod = DisplacementRealtimeLod(displayDetailLod, displayRawLod);
    const bool superResolution = (config.Flags & 1u) != 0u;
    // テクセル境界の段差が出始める近景から双三次補間（Catmull-Rom）を使い、遠景の余分な 5 タップ補間を省く。
    const bool cubic = realtimeLod < minLod + 0.5f;
    float deltaScale = 1.0f;
    if (cubic)
    {
        deltaScale = lerp(0.5f, 1.0f, saturate(fineLod - minLod));
    }
    const float2 fineDelta = exp2(fineLod) / size * deltaScale;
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
                                                true, mean, rawLod, detailLod, minLod, maxLod,
                                                smoothstep(0.15f, 0.8f, steepness), config);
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
                                        rawLod, detailLod, minLod, maxLod, 0.0f, config);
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
// VM インタープリターまたは変位細部専用シェーダー（MG_SPECIALIZED_DETAIL_FILE）が使えるときに有効。
#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
// 2x2 クアッドのどれかのレーン（ヘルパーレーンを含む）で value が真か。結果はクアッド内で揃う。
// 式の評価が無い版（マテリアルの専用シェーダー）でも、チャンク Plane のセル選び（DeferredPS）が使うので下の #if の外に置く
bool DisplacementQuadAny(bool value)
{
    const uint flag = value ? 1u : 0u;
    return (flag | QuadReadAcrossX(flag) | QuadReadAcrossY(flag) | QuadReadAcrossDiagonal(flag)) != 0u;
}
#endif

#if defined(MATERIAL_GRAPH_VM_INCLUDED) && \
    (!defined(MG_SPECIALIZED_PROGRAM_FILE) || defined(MG_SPECIALIZED_DETAIL_FILE)) && \
    !defined(MG_VM_STANDALONE)
#define DISPLACEMENT_REALTIME_DETAIL 1
#include "NeuralDisplacement.hlsli"
#ifdef MG_SPECIALIZED_DETAIL_FILE
#include MG_SPECIALIZED_DETAIL_FILE
#endif

// 式の値（0〜1。ベイクの 16 ビット UNORM と同じ範囲）。programSlot はテクスチャ表の番号 + 1
float DisplacementRealtimeTap(uint programSlot, float2 uv, float noiseFootprint, SamplerState materialSampler)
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
#ifdef MG_SPECIALIZED_DETAIL_FILE
    float height = 0.0f;
    [branch] if (programSlot != 0u && MaterialGraphDetailSpecializedMatches(LoadMaterialTexture(programSlot - 1u)))
    {
        height = EvaluateMaterialGraphDetailSpecialized(programSlot, input, materialSampler, noiseFootprint).BaseColor.x;
    }
    return isfinite(height) ? saturate(height) : 0.0f;
#else
    const float height =
        EvaluateMaterialGraphVmInterpreter(programSlot, input, materialSampler, noiseFootprint).BaseColor.x;
    return isfinite(height) ? saturate(height) : 0.0f;
#endif
}

// 1 セル分の勾配を 3 タップ（中心・+u・+v）で評価する。
// VM インタープリターの展開多重化によるシェーダー肥大化とレジスタスピルを防ぐため、
// [loop] 内の単一呼び出しに統一する。
float2 DisplacementRealtimeCellGradient(uint programSlot, float2 origin, float step, SamplerState materialSampler,
                                        float4 weights[NEURAL_DISPLACEMENT_SIDE], bool useNetwork)
{
    [branch] if (useNetwork && all(origin + step <= 1.0f))
    {
        return EvaluateNeuralDisplacement(weights, origin, step);
    }

    float h0 = 0.0f;
    float hu = 0.0f;
    float hv = 0.0f;
    [loop] for (uint tap = 0u; tap < 3u; ++tap)
    {
        float2 sampleUv = origin;
        if (tap == 1u)
        {
            sampleUv.x += step;
        }
        else if (tap == 2u)
        {
            sampleUv.y += step;
        }

        const float value = DisplacementRealtimeTap(programSlot, sampleUv, step, materialSampler);
        if (tap == 0u)
        {
            h0 = value;
        }
        else if (tap == 1u)
        {
            hu = value;
        }
        else
        {
            hv = value;
        }
    }
    return float2(hu - h0, hv - h0) / step;
}

#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
// 2x2 クアッドの 4 レーンが同じセルを指しているか。結果はクアッド内で揃う
bool DisplacementQuadSameCell(int2 cell)
{
    return all(QuadReadAcrossX(cell) == cell) && all(QuadReadAcrossY(cell) == cell) &&
           all(QuadReadAcrossDiagonal(cell) == cell);
}

// 1 セル分の勾配を、クアッドの各レーンが 1 回ずつ評価した高さの差分で求める（3 タップ → 1 タップ）。
// 隣の画素（横・縦）とのサンプル座標の差と高さの差から 2x2 の連立方程式を解く。
// クアッドの 4 レーンが揃って呼ぶこと（DisplacementQuadAny / DisplacementQuadSameCell で揃えた分岐の中）。
// 差分の間隔は 1 画素なので、帯域制限も 1 画素（step の 2 倍）で行い、画素より細かいオクターブを評価しない
float2 DisplacementRealtimeQuadCellGradient(uint programSlot, float2 origin, float step, SamplerState materialSampler)
{
    const float height = DisplacementRealtimeTap(programSlot, origin, 2.0f * step, materialSampler);

    // origin は 0〜1 へ折り返してあるので、隣との差が折り返しをまたいだら 1 周分を戻す
    float2 deltaX = QuadReadAcrossX(origin) - origin;
    float2 deltaY = QuadReadAcrossY(origin) - origin;
    deltaX -= round(deltaX);
    deltaY -= round(deltaY);
    const float heightDeltaX = QuadReadAcrossX(height) - height;
    const float heightDeltaY = QuadReadAcrossY(height) - height;

    // dot(deltaX, g) = heightDeltaX, dot(deltaY, g) = heightDeltaY をクラメルの公式で解く。
    // 面を真横から見て 2 方向の差がほぼ平行なときは勾配を出さない
    const float det = deltaX.x * deltaY.y - deltaX.y * deltaY.x;
    const float lengthSq = max(dot(deltaX, deltaX), dot(deltaY, deltaY));
    if (!(abs(det) > 1e-4f * lengthSq))
    {
        return float2(0.0f, 0.0f);
    }
    const float2 gradient = float2(heightDeltaX * deltaY.y - heightDeltaY * deltaX.y,
                                   heightDeltaY * deltaX.x - heightDeltaX * deltaY.x) / det;
    return all(isfinite(gradient)) ? gradient : float2(0.0f, 0.0f);
}
#endif

// 高さの UV 勾配（dh/duv）。worldContinuous = true はチャンク Plane（六角タイリング）、
// false は非チャンク Plane（UV 直接評価）。step は表示画素の大きさ（UV）で、差分が画素より細かい起伏を拾わない
float2 DisplacementRealtimeGradient(uint programSlot, float2 uv, DisplacementHexState state, float step,
                                    SamplerState materialSampler, bool neuralGradient, bool worldContinuous = true,
                                    bool quadShared = false)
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

#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
    // ニューラル近似を使うレーンがあるクアッドは、従来どおりレーンごとに評価する
    quadShared = quadShared && !DisplacementQuadAny(useNetwork);
#else
    quadShared = false;
#endif

    uint cellCount = 1u;
    if (worldContinuous)
    {
        cellCount = 3u;
    }

    float2 gradient = float2(0.0f, 0.0f);
    [loop] for (uint index = 0u; index < cellCount; ++index)
    {
        float weight = 1.0f;
        float2 origin = uv - floor(uv);
        float2 basisU = float2(1.0f, 0.0f);
        float2 basisV = float2(0.0f, 1.0f);
        int2 cell = int2(0, 0);

        if (worldContinuous)
        {
            cell = state.Cell3;
            weight = state.SharpWeights.z;
            if (index == 0u)
            {
                weight = state.SharpWeights.x;
                cell = state.Cell1;
            }
            else if (index == 1u)
            {
                weight = state.SharpWeights.y;
                cell = state.Cell2;
            }
            // クアッド共有では、どれかのレーンが使うセルを 4 レーン揃って評価する
            const bool cellUsed =
#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
                quadShared ? DisplacementQuadAny(weight > 0.0f) :
#endif
                           weight > 0.0f;
            if (!cellUsed)
            {
                continue;
            }
            DisplacementCellBasis(uv, cell, origin, basisU, basisV);
            // 高さマップの折り返し（WRAP）と同じく 0〜1 へ。差分の 3 点は同じだけずらすので、間で値が飛ばない
            origin -= floor(origin);
        }

        float2 sampleGradient;
#ifdef DISPLACEMENT_REALTIME_QUAD_SHARING
        [branch] if (quadShared && DisplacementQuadSameCell(cell))
        {
            sampleGradient = DisplacementRealtimeQuadCellGradient(programSlot, origin, step, materialSampler);
        }
        else
#endif
        {
            // 六角セルの境界をまたぐクアッドなど：レーンごとに 3 タップで評価する
            sampleGradient =
                DisplacementRealtimeCellGradient(programSlot, origin, step, materialSampler, weights, useNetwork);
        }
        if (!worldContinuous)
        {
            return sampleGradient;
        }
        // サンプル座標 = basisU * local.x + basisV * local.y + offset（local = uv - セル中心）なので、連鎖律で UV へ戻す
        gradient += weight * float2(dot(sampleGradient, basisU), dot(sampleGradient, basisV));
    }

    // SampleDisplacementHeightFromState と同じゲイン（重みの和の補正）
    const float3 sharp = state.SharpWeights;
    const float invNorm = rsqrt(max(dot(sharp, sharp), 0.36f));
    return gradient * lerp(1.0f, min(invNorm, 1.25f), 0.60f);
}
#endif

// 六角タイルでは UV と同じ回転を画素の微分にも適用する。
float PlaneHeightGrad(Texture2D map, SamplerState samp, float2 uv, float2 dx, float2 dy,
                      bool tiled, float mean)
{
    if (!tiled)
        return map.SampleGrad(samp, uv, dx, dy).r;

    const DisplacementHexState state = DisplacementEvaluateHex(uv);
    const float3 weights = state.SharpWeights;
    float offset = 0.0f;
    [loop] for (uint i = 0; i < 3; ++i)
    {
        if (weights[i] <= 0.0f)
            continue;
        const int2 cell = i == 0 ? state.Cell1 : (i == 1 ? state.Cell2 : state.Cell3);
        float2 origin, u, v;
        DisplacementCellBasis(uv, cell, origin, u, v);
        const float h = map.SampleGrad(samp, origin, u * dx.x + v * dx.y, u * dy.x + v * dy.y).r;
        offset += weights[i] * (h - mean);
    }
    const float invNorm = rsqrt(max(dot(weights, weights), 0.36f));
    return mean + offset * lerp(1.0f, min(invNorm, 1.25f), 0.60f);
}

// チャンク / 非チャンク Plane 共用：法線・マイクロキャビティ AO・高さセルフシャドウを 1 回のパスに統合する。
// 呼び出し側で既に取得した高さマップ寸法・LOD・六角状態・リアルタイム勾配を受け取り、重複評価と VM 多重展開を防ぐ。
// worldContinuous：true = チャンク Plane（六角タイリング）、false = 非チャンク Plane（UV 直接サンプル）
float3 EvaluateDisplacementPlaneSurfacePrepared(Texture2D heightMap, float2 size, float maxLod, float rawLod,
                                                float detailLod, float displayDetailLod, float fineLod, float mean,
                                                DisplacementHexState centerState, float3 normal, float2 heightUv,
                                                SamplerState heightSampler, float4 detail0, float4 detail1,
                                                float4x4 objectWorld, float3 lightDirection, bool hasLight,
                                                DisplacementDetailParams config, float realtimeWeight,
                                                float2 realtimeGradient, out float2 occlusion, out float centerHeight,
                                                out bool hasCenterHeight, float2 uvDx, float2 uvDy, bool worldContinuous)
{
    occlusion = float2(1.0f, 1.0f);
    centerHeight = 0.0f;
    hasCenterHeight = false;
    if (detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f || detail1.x <= 0.0f || detail1.y <= 0.0f)
    {
        return normal;
    }

    const float minLod = clamp(detail1.w, 0.0f, maxLod);
    const bool superResolution = (config.Flags & 1u) != 0u;

    float occlusionWeight = 0.0f;
    if ((config.Flags & 6u) != 0u)
    {
        // 急斜面で短軸だけが極端に縮む中遠景で 12 ステップ走査が誤発火しないよう、長軸との差は最大 1 ミップに抑える。
        const float occlusionLod = max(detailLod, rawLod - 1.0f);
        occlusionWeight = saturate(minLod + 2.0f - occlusionLod);
    }
    const bool computeCavity = occlusionWeight > 0.0f && (config.Flags & 2u) != 0u;
    const bool needBakedGradient = detail1.z > 0.0f && realtimeWeight < 1.0f;
    const float displayRawLod = DisplacementDisplayDetailLod(rawLod, config);
    const float realtimeLod = DisplacementRealtimeLod(displayDetailLod, displayRawLod);
    // テクセル境界の段差が出始める近景かつベイク勾配を使うときだけ双三次補間（Catmull-Rom）を行う。
    // 急斜面などで短軸だけテクセルが拡大される場合も、バイリニアの段差が見えるので双三次にする。
    const bool cubic =
        needBakedGradient && (realtimeLod < minLod + 0.5f || DisplacementTexelMagnified(detailLod, fineLod));
    const bool anisotropic = rawLod > 0.0f && rawLod - detailLod > 0.5f;
    const float2 texelUv = exp2(fineLod) / size;
    float deltaScale = 1.0f;
    if (cubic)
    {
        deltaScale = lerp(0.5f, 1.0f, saturate(fineLod - minLod));
    }
    const float2 fineDelta = texelUv * deltaScale;
    const float2 mipSize = max(floor(size / exp2(floor(fineLod))), float2(1.0f, 1.0f));

    float hu0 = 0.0f;
    float hu1 = 0.0f;
    float hv0 = 0.0f;
    float hv1 = 0.0f;
    float2 gradient = float2(0.0f, 0.0f);
    const bool sampledNeighbors = needBakedGradient || (detail1.z > 0.0f && computeCavity);

    if (sampledNeighbors)
    {
        [branch] if (anisotropic)
        {
            const float2 du = float2(fineDelta.x, 0);
            const float2 dv = float2(0, fineDelta.y);
            hu0 = PlaneHeightGrad(heightMap, heightSampler, heightUv - du, uvDx, uvDy, worldContinuous, mean);
            hu1 = PlaneHeightGrad(heightMap, heightSampler, heightUv + du, uvDx, uvDy, worldContinuous, mean);
            hv0 = PlaneHeightGrad(heightMap, heightSampler, heightUv - dv, uvDx, uvDy, worldContinuous, mean);
            hv1 = PlaneHeightGrad(heightMap, heightSampler, heightUv + dv, uvDx, uvDy, worldContinuous, mean);
        }
        else
        {
            SampleDisplacementNeighborsSized(heightMap, heightSampler, heightUv, fineDelta, fineLod, worldContinuous, mean,
                                             cubic, mipSize, centerState, worldContinuous, hu0, hu1, hv0, hv1);
        }
        if (needBakedGradient)
        {
            gradient = float2(hu1 - hu0, hv1 - hv0) / (2.0f * fineDelta);
        }
    }

    // 先に法線を確定させ、主光源に対して背面となる斜面では 12 ステップのセルフシャドウ走査を完全に省く。
    float3 finalNormal = normal;
    if (detail1.z > 0.0f)
    {
        if (realtimeWeight >= 1.0f)
        {
            gradient = realtimeGradient;
        }
        else
        {
            const float steepness = length(gradient * detail0.y / float2(detail1.x, detail1.y));
            if (realtimeWeight > 0.0f)
            {
                gradient = lerp(gradient, realtimeGradient, realtimeWeight);
            }
            [branch] if (superResolution)
            {
                gradient += DisplacementSuperResolution(heightMap, heightSampler, heightUv, size, gradient, true,
                                                        worldContinuous, mean, rawLod, detailLod, minLod, maxLod,
                                                        smoothstep(0.15f, 0.8f, steepness), config) *
                            (1.0f - realtimeWeight);
            }
        }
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

    if (occlusionWeight > 0.0f)
    {
        const bool computeSelfShadow = hasLight && (config.Flags & 4u) != 0u && dot(finalNormal, lightDirection) > 0.0f;
        if (computeCavity || computeSelfShadow)
        {
            const float2 texelLocal = float2(detail1.x, detail1.y) * texelUv;
            const float meanTexel = max(0.5f * (texelLocal.x + texelLocal.y), 1e-6f);
            const float scale = detail0.y;
            float h0 = 0.0f;
            if (anisotropic)
            {
                h0 = PlaneHeightGrad(heightMap, heightSampler, heightUv, uvDx, uvDy, worldContinuous, mean);
            }
            else if (worldContinuous)
            {
                h0 = SampleDisplacementHeightFromState(heightMap, heightSampler, heightUv, fineLod, mean, false,
                                                       mipSize, centerState);
            }
            else
            {
                h0 = heightMap.SampleLevel(heightSampler, heightUv, fineLod).r;
            }
            centerHeight = h0;
            hasCenterHeight = true;
            if (computeCavity)
            {
                float neighborAvg;
                float stepCompensation = 1.0f;
                if (sampledNeighbors)
                {
                    // 勾配計算で既に取得済みの隣接 4 点を共用し、追加の 4 サンプルを省く。
                    // Catmull-Rom 領域で差分幅が 0.5 テクセルへ縮む分だけラプラシアン係数を滑らかに補正する。
                    neighborAvg = (hu0 + hu1 + hv0 + hv1) * 0.25f;
                    const float halfStepWeight = saturate((1.0f - deltaScale) * 2.0f);
                    stepCompensation = lerp(1.0f, 2.5f, halfStepWeight);
                }
                else
                {
                    float cu0;
                    float cu1;
                    float cv0;
                    float cv1;
                    SampleDisplacementNeighborsSized(heightMap, heightSampler, heightUv, texelUv, fineLod,
                                                     worldContinuous, mean, false, mipSize, centerState,
                                                     worldContinuous, cu0, cu1, cv0, cv1);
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
                        float2 rayOrigin = float2(0.0f, 0.0f);
                        float2 rayBasisU = float2(1.0f, 0.0f);
                        float2 rayBasisV = float2(0.0f, 1.0f);
                        bool singleCellRay = false;
                        if (worldContinuous)
                        {
                            singleCellRay = DisplacementTryGetSingleCellBasis(
                                centerState, heightUv, maxRayUv, rayOrigin, rayBasisU, rayBasisV);
                        }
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
                            [branch] if (anisotropic)
                            {
                                sampleHeight = PlaneHeightGrad(heightMap, heightSampler, heightUv + rayUvStep * (float)index,
                                                               uvDx, uvDy, worldContinuous, mean);
                            }
                            else if (!worldContinuous)
                            {
                                sampleHeight = heightMap.SampleLevel(heightSampler,
                                                                     heightUv + rayUvStep * (float)index, fineLod)
                                                   .r;
                            }
                            else if (singleCellRay)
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
                            // 探索距離の端で新しい遮蔽物が突然現れないよう、最後の一歩を連続的に加重する。
                            const float coverage = saturate(maxShadowSteps * occlusionWeight - (float)(index - 1u));
                            shadow = max(shadow, saturate((terrainRise - rayRise - bias) / softness) * fade * coverage);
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
// 事前に評価した高さ・LOD・六角状態を共用してレイ始点リフトを求める（GetDimensions と中心高さサンプルの重複を省く）。
float DisplacementPlaneRayLiftPrepared(Texture2D heightMap, float fineLod, float mean, DisplacementHexState centerState,
                                       float2 heightUv, SamplerState heightSampler, float4 detail0, float4x4 objectWorld,
                                       float3 worldPos, float3 cameraPos, float sampledCenterHeight,
                                       bool hasSampledCenterHeight, bool worldContinuous = true,
                                       float localBaseHeight = 0.0f)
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

    float fineHeight = sampledCenterHeight;
    if (!hasSampledCenterHeight)
    {
        if (worldContinuous)
        {
            fineHeight = SampleDisplacementHeightFromState(heightMap, heightSampler, heightUv, fineLod, mean, false,
                                                           float2(1.0f, 1.0f), centerState);
        }
        else
        {
            fineHeight = heightMap.SampleLevel(heightSampler, heightUv, fineLod).r;
        }
    }

    float fieldHeight = 0.0f;
    if (worldContinuous)
    {
        fieldHeight = detail0.y * fineHeight;
    }
    else
    {
        // 非チャンク BLAS は mip 0 で頂点変位しているため、中・遠景で fineLod が粗くても
        // BLAS の山頂を越えられるよう mip 0 と fineLod の高い側を採用する。
        float heightMip0 = fineHeight;
        if (fineLod > 0.0f)
        {
            heightMip0 = heightMap.SampleLevel(heightSampler, heightUv, 0.0f).r;
        }
        fieldHeight = max(detail0.y * heightMip0, detail0.y * fineHeight);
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
    // 水平付近で視線に沿って遠くまで移動すると、別の斜面からレイが出てしまう。
    // 逆数を三次曲線で接続し、水平で距離・傾きともに 0、接続点で 1/facing と同じ値・傾きにする。
    const float grazingLimit = 0.4f;
    const float t = saturate(facing / grazingLimit);
    const float weight = t * t * (4.0f - 3.0f * t);
    return abs(rise) * weight / max(facing, grazingLimit);
}

float DisplacementPlaneRayLift(float2 uv, float2 duvdx, float2 duvdy, SamplerState heightSampler, float4 detail0,
                               float4 detail1, float4x4 objectWorld, float3 worldPos, float3 cameraPos,
                               bool worldContinuous = true, float localBaseHeight = 0.0f)
{
    if (detail0.x < 0.0f || detail0.x >= 512.0f || detail0.y == 0.0f)
    {
        return 0.0f;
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
    float mean = 0.5f;
    DisplacementHexState centerState = (DisplacementHexState)0;
    if (worldContinuous)
    {
        mean = heightMap.SampleLevel(heightSampler, float2(0.5f, 0.5f), maxLod).r;
        centerState = DisplacementEvaluateHex(heightUv);
    }
    return DisplacementPlaneRayLiftPrepared(heightMap, fineLod, mean, centerState, heightUv, heightSampler, detail0,
                                            objectWorld, worldPos, cameraPos, 0.0f, false, worldContinuous,
                                            localBaseHeight);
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
