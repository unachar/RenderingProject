#ifndef CLOUD_COMMON
#define CLOUD_COMMON
#define SHADER_POSTPROCESS
#include "common.hlsl"
#include "CelestialLighting.hlsli"

Texture2D<float> CloudSceneDepth : register(t30);
Texture2D<float4> CloudScatteringTransmittance : register(t33);
Texture2D<float2> CloudDepth : register(t34);
Texture2D<float4> CloudSceneMaterial : register(t35);
#include "CloudMedium.hlsli"

float SceneRayDistance(float2 uv)
{
    uint2 pixel = min(uint2(uv * CloudExtent.xy), uint2(CloudExtent.xy) - 1);
    // DeferredLightingPS と合わせ、空と環境のメッシュは遮蔽物ではなく背景として扱う。
    if (CloudSceneMaterial.Load(int3(pixel, 0)).a < -0.5)
    {
        return CloudTrace.x;
    }
    float depth = CloudSceneDepth.Load(int3(pixel, 0));
    if (depth <= 0.0f)
    {
        return CloudTrace.x;
    }
    float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    return min(length(ReconstructPostProcessWorldPositionCommon(uv, depth) - origin), CloudTrace.x);
}

struct CloudOutput
{
    float4 Color : SV_Target0; // RGB = 散乱、A = 透過率。不透明度ではない。
    float2 Depth : SV_Target1; // シーンのレイ距離、不透明度で重み付けした雲のレイ距離。
};

// 低食い違い量列（Halton）の 1 次元。時間方向に蓄積するピクセル内のずらしに使う。
float CloudHalton(uint index, uint base)
{
    float result = 0;
    float fraction = 1;
    [loop] while (index > 0)
    {
        fraction /= base;
        result += fraction * (index % base);
        index /= base;
    }
    return result;
}

// デバッグ表示の既定値で初期化した出力（レイが雲の層に入らない場合もこの値を返す）。
CloudOutput CloudEmptyOutput(float sceneDistance)
{
    CloudOutput output;
    output.Color = float4(0, 0, 0, 1);
    if (CloudQuality.z > 0)
    {
        output.Color = float4(0, 0, 0, 0);
    }
    if (CloudQuality.z == 2 || CloudQuality.z == 4)
    {
        output.Color.rgb = 1;
    }
    output.Depth = float2(sceneDistance, CloudTrace.x);
    return output;
}

// 多重散乱の 3 オクターブ（Wrenninge 2013）。位相関数は視線と光の角度だけで決まり、
// 密度サンプルによらない。寄与の比 1 : 0.5 : 0.25 とその正規化もレイごとにまとめる。
float3 CloudPhaseWeights(float cosine)
{
    return float3(CloudPhase(cosine, 1.0), CloudPhase(cosine, 0.5), CloudPhase(cosine, 0.25)) *
           (float3(1.0, 0.5, 0.25) / 1.75);
}

// 区間内の消散を一定としたとき、区間 [0, 1] 内での吸収位置の重心。
// ∫ x exp(-τx) dx / ∫ exp(-τx) dx = 1/τ - T/(1-T)。薄い区間での桁落ちは級数で避ける。
float CloudSegmentCentroid(float tau, float transmission)
{
    return tau < 0.125 ? 0.5 - tau / 12.0 : rcp(max(tau, 0.125)) - transmission / max(1 - transmission, 0.1);
}

// 透視投影では隣のレイとの方向差、正投影では平行なレイの始点の間隔を使う。
float2 CloudPixelSpread(float2 uv, float3 ray, float width, float4x4 inverseViewProjection)
{
    [branch] if (CameraProjectionIsOrthographic(inverseViewProjection))
    {
        // 行ベクトルの NDC の x だけを 2 / width 動かす。遠い座標同士の減算は桁落ちする。
        float w = abs(inverseViewProjection[3][3]);
        float span = 2.0 * length(inverseViewProjection[0].xyz);
        if (!(w > 1e-6) || !(width > 0) || !isfinite(span))
        {
            return 0;
        }
        return float2(0, span / (w * width));
    }
    float3 neighborRay = CameraRayDirection(uv + float2(1.0 / width, 0), inverseViewProjection);
    return float2(length(neighborRay - ray), 0);
}

float CloudFootprintAtDistance(float2 pixelSpread, float distance)
{
    return pixelSpread.x * distance + pixelSpread.y;
}

// 地表のワールド Y と m / ワールド単位。手動の雲でも照明には同じ大気の座標系を使う。
// 単位情報のない旧バッファは、消散係数を長さと取り違えず従来の照明で描く。
bool CloudAtmosphereMapping(out float ground, out float metersPerUnit)
{
    ground = 0;
    metersPerUnit = 1;
    float2 mapping = 0;
    if (CloudUsesSimulation())
    {
        if (!(CloudSimulation.z > 0 && CloudSimulationVertical.y > 0))
        {
            return false;
        }
        mapping = float2(CloudSimulationVertical.x, CloudShape.w);
    }
    else if (CloudSimulation.w == 0 && all(CloudOptics.zw == 0))
    {
        // ノイズ雲の CloudShape.w はワールド単位あたりの消散係数。上書きしない。
        mapping = CloudOptics.xy;
    }
    if (!isfinite(mapping.x) || !(mapping.y >= 0.01 && mapping.y <= 1000))
    {
        return false;
    }
    ground = mapping.x;
    metersPerUnit = mapping.y;
    return true;
}

// Bruneton の GetTransmittanceToSun と同じく、局所地平線より上に出ている太陽円盤の面積を近似。
// 半径 r = R+h を両辺に掛け、低空の sqrt(r² - R²) の桁落ちを避ける。
float CloudSunDiscFraction(float altitude, float sunY)
{
    float h = max(altitude, 0);
    float horizon = sqrt(h * (2 * kLutGroundRadius + h));
    float halfWidth = 0.00465 * kLutGroundRadius;
    float x = clamp((sunY * (kLutGroundRadius + h) + horizon) / halfWidth, -1, 1);
    // 円弧の面積率 1/2 + (asin(x) + x sqrt(1-x²)) / π の近似。
    // smoothstep に 5 次の補正を加え、両端の値と傾きを保ったまま最大誤差を 1% 未満にする。
    float wing = 1 - x * x;
    return saturate(0.5 + x * (0.5 + wing * (0.25 - 0.15 * wing)));
}

// 太陽中心の光線が地表に接する高度 R (1/cos - 1)。円盤の一部だけが見えるときも、
// 大気の透過率は接線のすぐ上で評価し、惑星による遮蔽は円盤の面積で一度だけ掛ける。
float CloudSolarTangentAltitude(float sunY)
{
    float down = max(-sunY, 0);
    float horizontal = sqrt(max(1 - down * down, 1e-6));
    return kLutGroundRadius * down * down / (horizontal * (1 + horizontal)) + 2.0;
}

// 1 本の視線に沿って雲を積分する。画面のレイマーチ（MarchCloud）と、反射用の全方向パノラマ
// （CloudPanoramaPS）で共有する。
//   origin, ray     ：視線の始点と単位方向
//   sceneDistance   ：不透明な物体までの距離（これより奥は積分しない）
//   pixelSpread     ：詳細ノイズのフィルター幅（x: 距離に比例する幅、y: 始点での幅）
//   pixel           ：ステップ開始位置のずらし（ディザー）に使う整数座標
//   animated        ：ずらしをフレームごとに動かすか（時間方向に蓄積する場合だけ true）
// 1 区間を細かく進むときのステップ数。粗くてよい用途（反射用パノラマ）は include の前に定義し直して減らす。
#ifndef CLOUD_VIEW_STEPS
#define CLOUD_VIEW_STEPS CloudQuality.x
#endif

CloudOutput MarchCloudRay(float3 origin, float3 ray, float sceneDistance, float2 pixelSpread, float2 pixel,
                          bool animated)
{
    CloudOutput output = CloudEmptyOutput(sceneDistance);
    const uint frame = (uint)CloudTemporal.x;
    float2 intervals[4];
    uint intervalCount = CloudIntervals(origin, ray, sceneDistance, intervals);
    if (intervalCount == 0)
    {
        return output;
    }
    float2 heightBounds = CloudHeightBounds();
    float ground, metersPerUnit;
    const bool physicalHeights = CloudAtmosphereMapping(ground, metersPerUnit);
    float2 altitude = (heightBounds - ground) * metersPerUnit;
    const float atmosphereHeight = kLutAtmosphereRadius - kLutGroundRadius;
    if (physicalHeights)
    {
        altitude = clamp(altitude, 0, atmosphereHeight);
    }
    float3 sunDirection = SafeNormalizeCommon(SkySunDirection.xyz, float3(0, 1, 0));
    float3 sunRadiance = 0;
    int sunIndex = CloudSunIndex();
    if (sunIndex >= 0)
    {
        sunRadiance = max(LightColors[sunIndex].rgb * LightColors[sunIndex].w, 0);
    }
    // 大気積分はレイの両端でのみ行う。日中の月・地平線下に完全に沈んだ太陽は積分しない。
    float2 solarAltitude = altitude;
    const bool nearHorizon = physicalHeights && sunDirection.y < 0.00465;
    bool sunVisible = physicalHeights || sunDirection.y > -0.02;
    [branch] if (nearHorizon)
    {
        sunVisible = CloudSunDiscFraction(altitude.y, sunDirection.y) > 0;
        solarAltitude = min(max(altitude, CloudSolarTangentAltitude(sunDirection.y)), atmosphereHeight);
    }
    float3 solarBottom = 0;
    float3 solarTop = 0;
    [branch] if (sunVisible && any(sunRadiance > 0))
    {
        solarBottom = sunRadiance * CelestialAtmosphereTransmission(solarAltitude.x, sunDirection);
        solarTop = sunRadiance * CelestialAtmosphereTransmission(solarAltitude.y, sunDirection);
    }
    const bool sunLit = any(solarTop > 0);
    float3 moonDirection = VirtualMoonDirection();
    float3 moonIrradiance = VirtualMoonIrradiance();
    float3 moonBottom = 0;
    float3 moonTop = 0;
    [branch] if (any(moonIrradiance > 0))
    {
        moonBottom = moonIrradiance * CelestialAtmosphereTransmission(altitude.x, moonDirection);
        moonTop = moonBottom;
        [branch] if (physicalHeights)
        {
            moonTop = moonIrradiance * CelestialAtmosphereTransmission(altitude.y, moonDirection);
        }
    }
    const bool moonLit = any(moonTop > 0) && moonDirection.y > 0;
    float3 sunPhase = 0;
    float3 moonPhase = 0;
    [branch] if (sunLit)
    {
        sunPhase = CloudPhaseWeights(dot(ray, sunDirection));
    }
    [branch] if (moonLit)
    {
        moonPhase = CloudPhaseWeights(dot(ray, moonDirection));
    }
    float twilight = smoothstep(-0.12, 0.04, sunDirection.y) * (1 - smoothstep(0.04, 0.30, sunDirection.y));
    float3 ambientColor = lerp(float3(0.006, 0.009, 0.016),
                               max(AtmosphereColor0.rgb, 0) * max(SkyParameters.z, 0) * 0.05, SkyParameters.y);
    ambientColor = lerp(ambientColor, float3(0.12, 0.035, 0.018) * max(SkyParameters.z, 0) * 0.05, twilight);
    float3 ambient = ambientColor * CloudLighting.y;
    // 光マーチの長さ：雲の厚みに比例（数 km の全区間ではなく、自己遮蔽に効く範囲）
    const float unitsPerMeter = rcp(metersPerUnit);
    const float layerThickness = max(heightBounds.y - heightBounds.x, unitsPerMeter);
    const float lightMarchLength = clamp(layerThickness * 0.6, 50.0 * unitsPerMeter, 3000.0 * unitsPerMeter);
    const float inverseSolarSpan = rcp(max(solarAltitude.y - solarAltitude.x, 1e-5));
    // ステップの開始位置のずらし（Interleaved Gradient Noise）。
    // 固定の IGN は斜めの縞模様がそのまま見えるので、蓄積時はフレームごとに模様を動かし（Jimenez 2014）、
    // 黄金比の加算で各ピクセルの値も一様に巡らせる。
    float2 ditherPixel = animated ? pixel + 5.588238 * float(frame & 63u) : pixel;
    float jitter = frac(52.9829189 * frac(dot(ditherPixel, float2(0.06711056, 0.00583715))));
    if (animated)
    {
        jitter = frac(jitter + 0.61803399 * float(frame & 255u));
    }
    float offset = lerp(0.5, jitter, CloudLighting.w);
    float transmittance = 1;
    float3 scattering = 0;
    float3 debugLighting = 0;
    float densityIntegral = 0;
    float depthWeight = 0;
    float weightedDepth = 0;
    uint steps = 0;
    float occupiedDistance = 0;
    const float extinction = max(CloudShape.w, 0.000001);
    [loop] for (uint interval = 0; interval < intervalCount; ++interval)
    {
        float intervalStart = intervals[interval].x;
        float intervalLength = intervals[interval].y - intervalStart;
        occupiedDistance += intervalLength;
        // 最適化：空白は 4 倍の粗いステップ（基本形状のみ）で進み、雲に当たったら 1 ステップ戻って細かく進む。
        // 細かいステップは従来と同じ長さ（区間 / ステップ数）なので、密な部分の品質は落ちない。
        // 遠くの薄い雲でも距離の加算誤差でサンプル数が変わらないよう整数で区間をたどる。
        const uint sampleCount = max(CLOUD_VIEW_STEPS, 1u);
        const float fineStep = intervalLength / float(sampleCount);
        uint sampleIndex = 0;
        uint skipped = 0;
        bool fine = false;
        uint emptyRun = 0;
        [loop] while (sampleIndex < sampleCount)
        {
            float distance = intervalStart + (float(sampleIndex) + offset) * fineStep;
            float3 position = origin + ray * distance;
            CloudSampleFootprint = CloudFootprintAtDistance(pixelSpread, distance);
            if (!fine)
            {
                // 粗い探索
                ++steps;
                if (CloudDensityLod(position, false) < 0.00001 && CloudQuality.z != 3)
                {
                    sampleIndex += 4;
                    skipped = 3;
                    continue;
                }
                // 実際に飛ばした 3 点だけを戻す。細かい探索から切り替えた直後は再評価しない。
                fine = true;
                emptyRun = 0;
                if (skipped != 0)
                {
                    sampleIndex -= skipped;
                    skipped = 0;
                    continue;
                }
            }
            ++steps;
            float density = CloudDensity(position);
            if (density < 0.00001 && CloudQuality.z != 3)
            {
                // 連続して空なら粗い探索へ戻る
                if (++emptyRun >= 6)
                {
                    fine = false;
                }
                ++sampleIndex;
                continue;
            }
            emptyRun = 0;
            float heightFraction = saturate((position.y - heightBounds.x) / layerThickness);
            float3 solarIncident = 0;
            float3 moonIncident = 0;

            // 光マーチと、位置によって変わる各オクターブの透過率だけをここで求める。
            const float3 attenuation = -extinction * float3(1.0, 0.4, 0.16);
            float sunDepth = 0;
            float sunLight = 0;
            float moonLight = 0;
            [branch] if (sunLit)
            {
                float solarFraction = heightFraction;
                float visibleDisc = 1;
                [branch] if (nearHorizon)
                {
                    float h = (position.y - ground) * metersPerUnit;
                    solarFraction = saturate((h - solarAltitude.x) * inverseSolarSpan);
                    visibleDisc = CloudSunDiscFraction(h, sunDirection.y);
                }
                solarIncident = lerp(solarBottom, solarTop, solarFraction) * visibleDisc;
                sunDepth = CloudMarchOpticalDepth(position, sunDirection, lightMarchLength);
                sunLight = dot(sunPhase, exp(sunDepth * attenuation));
            }
            [branch] if (moonLit)
            {
                moonIncident = lerp(moonBottom, moonTop, heightFraction);
                float moonDepth = CloudMarchOpticalDepth(position, moonDirection, lightMarchLength);
                moonLight = dot(moonPhase, exp(moonDepth * attenuation));
            }
            float powder = 1 + CloudLighting.z * (1 - exp(-2 * density)); // 従来と同じパウダー効果
            // 環境光：雲の上部ほど空に開けて明るく、雲底は周囲の雲による遮蔽と地面反射でやや冷たく沈む。
            float heightOcclusion = lerp(0.42, 1.25, pow(heightFraction, 0.85));
            float selfShadowAmbient = lerp(0.72, 1.0, exp(-sunDepth * extinction * 0.12));
            float3 ambientTint = lerp(float3(0.84, 0.90, 1.02), float3(1.04, 1.01, 0.98), heightFraction);
            float3 ambientSample = ambient * heightOcclusion * selfShadowAmbient * ambientTint;
            [branch] if (CloudUsesSimulation() && CloudSimulationVertical.w > 0)
            {
                // 雲解像モデル：高さで一様に変えるのではなく、真上の雲による遮りで塔ごとに陰影をつける
                float skyVisibility = CloudSimulationSkyVisibility(position, lightMarchLength);
                ambientSample = ambient * lerp(0.4, 1.3, skyVisibility) * lerp(0.8, 1.05, heightFraction);
            }
            float3 lighting = (solarIncident * sunLight + moonIncident * moonLight) * powder + ambientSample;

            // ---- ステップ内の解析積分（散乱アルベド 1）：ステップ長が変わっても明るさが変わらない
            float tau = density * extinction * fineStep;
            float sampleT = exp(-tau);
            float weight = transmittance * (1 - sampleT);
            scattering += weight * lighting;
            debugLighting += lighting;
            densityIntegral += density * fineStep;
            // 密度の評価位置はジッターさせても、再投影用の距離には区間の重心を使う。
            float depthFraction = CloudSegmentCentroid(tau, sampleT);
            weightedDepth += (intervalStart + (float(sampleIndex) + depthFraction) * fineStep) * weight;
            depthWeight += weight;
            transmittance *= sampleT;
            ++sampleIndex;
            if (transmittance < 0.01)
            {
                break;
            }
        }
        if (transmittance < 0.01)
        {
            break;
        }
    }
    output.Color = float4(scattering, transmittance);
    output.Depth.y = depthWeight > 0.000001 ? weightedDepth / depthWeight : CloudTrace.x;
    if (CloudQuality.z == 1)
    {
        output.Color = float4(saturate(densityIntegral / max(occupiedDistance, 0.0001)).xxx, 0);
    }
    if (CloudQuality.z == 2)
    {
        output.Color = float4(transmittance.xxx, 0);
    }
    if (CloudQuality.z == 3)
    {
        output.Color = float4(debugLighting / max((float)steps, 1), 0);
    }
    if (CloudQuality.z == 4)
    {
        output.Color = float4((output.Depth.y / CloudTrace.x).xxx, 0);
    }
    if (CloudQuality.z == 5)
    {
        output.Color = float4(saturate(float(steps) / (CloudQuality.x * intervalCount)).xxx, 0);
    }
    return output;
}

// temporal = true は時間方向に蓄積するレイマーチ（CloudResolvePS が履歴と混ぜる）。
// レイの向きをピクセル内で、ステップの開始位置をフレームごとに変え、蓄積で縞と段差を平均して消す。
// temporal = false は蓄積されない合成時のフォールバック用で、フレーム間で変わらない値を使う。
CloudOutput MarchCloud(float2 uv, float2 pixel, bool temporal)
{
    float sceneDistance = SceneRayDistance(uv);
    if (CloudQuality.z >= 6)
    {
        CloudOutput output = CloudEmptyOutput(sceneDistance);
        float3 noiseUv = float3(uv, CloudTrace.y);
        float noise = CloudQuality.z == 6 ? CloudBaseNoise.SampleLevel(CloudWrap, noiseUv, 0)
                                          : CloudDetailNoise.SampleLevel(CloudWrap, noiseUv, 0);
        output.Color = float4(noise.xxx, 0);
        return output;
    }
    const bool animated = temporal && CloudTemporal.z > 0.5;
    const uint frame = (uint)CloudTemporal.x;
    float2 marchUv = uv;
    if (animated)
    {
        // 16 フレーム周期の Halton(2, 3) でピクセル内をずらす（スーパーサンプリングの代わり）。
        float2 subPixel = float2(CloudHalton((frame & 15u) + 1u, 2u), CloudHalton((frame & 15u) + 1u, 3u)) - 0.5;
        marchUv += subPixel * CloudLighting.w / CloudExtent.zw; // ジッターの強さで縮める
    }
    float3 ray = ReconstructPostProcessViewRayCommon(marchUv);
    float3 origin = CameraRayOrigin(marchUv, PPCameraPos.xyz, PPInvViewProjection);
    // 合成時のフォールバックも雲バッファの解像度に合わせる。
    const float2 pixelSpread = CloudPixelSpread(marchUv, ray, CloudExtent.z, PPInvViewProjection);
    return MarchCloudRay(origin, ray, sceneDistance, pixelSpread, pixel, animated);
}
#endif
