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
// 大気 LUT（ルート引数 10：t40/t41 と遠景のかすみの t40 space1、クランプサンプラー s4）。
// 雲を照らす空の光と、雲の手前の霧・かすみ（CloudMediaInFront.hlsli）に使う。
#define SKY_LUT 1
#define SKY_LUT_SCATTER_REGISTER t40
#define SKY_LUT_TRANSMISSION_REGISTER t41
#define SKY_LUT_SAMPLER_REGISTER s4
#include "SkyAtmosphere.hlsli"

float SceneRayDistance(float2 uv, out bool background)
{
    uint2 pixel = min(uint2(uv * CloudExtent.xy), uint2(CloudExtent.xy) - 1);
    // DeferredLightingPS と合わせ、空と環境のメッシュは遮蔽物ではなく背景として扱う。
    background = true;
    if (CloudSceneMaterial.Load(int3(pixel, 0)).a < -0.5)
    {
        return CloudTrace.x;
    }
    float depth = CloudSceneDepth.Load(int3(pixel, 0));
    if (depth <= 0.0f)
    {
        return CloudTrace.x;
    }
    // 最大追跡距離より遠い物体も距離は CloudTrace.x になる。背景かどうかは丸める前に渡す。
    background = false;
    float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    return min(length(ReconstructPostProcessWorldPositionCommon(uv, depth) - origin), CloudTrace.x);
}

float SceneRayDistance(float2 uv)
{
    bool background;
    return SceneRayDistance(uv, background);
}

struct CloudOutput
{
    float4 Color : SV_Target0; // RGB = 散乱、A = 透過率。不透明度ではない。
    float2 Depth : SV_Target1; // シーンのレイ距離、不透明度で重み付けした雲のレイ距離。
};

// 強い逆光で鋭い前方散乱が FP16 を超える場合にも、履歴に Inf を書かない。
// 位相関数・視線積分・手前の媒質による減衰は FP32 のまま、各描画先への出力時にだけ制限する。
float4 CloudTargetColor(float4 color)
{
    return float4(min(color.rgb, 65504.0), color.a);
}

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


// The LUT and the analytic fallback are axially symmetric about the local vertical and depend only on
// relative solar azimuth. In this frame the sun is at azimuth zero: rotating the sun in world space
// cannot rotate a bright aureole through a fixed world-axis tap and pulse the ambient cloud light.
// Two Gauss-Legendre rings in cos(zenith) integrate the smooth vertical profile. Because +/-azimuth
// are symmetric, midpoint samples on [0, pi] represent 6 lower-ring and 4 upper-ring directions.
void CloudUpperSkyMoments(float3 towardSun, out float3 meanRadiance, out float3 irradianceOverPi)
{
    const float3 sunFrame = float3(length(towardSun.xz), towardSun.y, 0);
    // The display LUT was built at camera height, not cloud height.
    const float viewHeight = kLutGroundRadius + max(AtmosphereCamera.y, 2.0);
    meanRadiance = 0;
    irradianceOverPi = 0;
    [unroll] for (uint i = 0; i < 5; ++i)
    {
        const float3 dir = kCloudSkyTaps[i].xyz;
        float3 sky;
        float3 viewTransmission;
        [branch] if (!SampleSkyViewLut(dir, sunFrame, viewHeight, sky, viewTransmission))
        {
            float3 origin = float3(0, viewHeight, 0);
            float endDistance = max(SkySphereIntersection(origin, dir, kLutAtmosphereRadius).y, 0);
            MarchPhysicalSky(dir, origin, sunFrame, endDistance, 4, 1, sky, viewTransmission);
        }
        float3 sampleRadiance = sky * kCloudSkyTaps[i].w;
        meanRadiance += sampleRadiance;                      // (1/2pi) integral L dOmega
        irradianceOverPi += sampleRadiance * (2.0 * dir.y); // (1/pi) integral L cos(theta) dOmega
    }
    const float skyScale = max(SkyParameters.z, 0);
    meanRadiance *= skyScale;
    irradianceOverPi *= skyScale;
}

// Cloud-local upper hemisphere at the world-space cloud bounds; the ground cosine
// moment is evaluated at a separate, fixed altitude and is invariant under camera motion.
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
Texture2D<float4> CloudSkyAmbientLut : register(t41, space1);

float CloudSkyAltitudeU(float altitude)
{
    const float h = clamp(altitude, kCloudSkyAltitudes[0], kCloudSkyAltitudes[kCloudSkyAltitudeCount - 1]);
    uint lower = 0;
    [unroll] for (uint i = 1; i < kCloudSkyAltitudeCount - 1; ++i)
    {
        lower = h >= kCloudSkyAltitudes[i] ? i : lower;
    }
    const float weight = saturate((h - kCloudSkyAltitudes[lower]) /
                                  (kCloudSkyAltitudes[lower+1] - kCloudSkyAltitudes[lower]));
    return (float(lower) + 0.5 + weight) / float(kCloudSkyAltitudeCount + 1);
}

float3 CloudSkyAtAltitude(float altitude)
{
    return CloudSkyAmbientLut.SampleLevel(SkyLutSampler, float2(CloudSkyAltitudeU(altitude), 0.25), 0).rgb;
}
#endif

// 光を厚さ τ の雲越しに受けたときの、直達光と散乱光を合わせた透過率（2 流近似、保存散乱）。
// 散乱で光は回り込むので exp(-τ) よりずっと緩く減る。異方性 g が大きいほど前方へ抜けやすい。
float CloudDiffuseTransmittance(float opticalDepth, float g)
{
    return rcp(1 + 0.75 * (1 - g) * opticalDepth);
}

// 太陽・月の照度 1 あたり、消散 1 あたりに、視線方向へ散乱される光（散乱アルベド 1）。
//   1 次（単一散乱）：位相関数 × 直達光の透過率。前方の銀の縁や、薄い縁の輝きはここから出る。
//   2 次以上：雲の中で何度も散乱した光は向きがほぼそろわない。2 流近似の透過光束から直達分を
//   引いた拡散光束 F が前後両側にあるとみなすと、等方位相で散乱される光は F / π。
//   表面（τ = 0）では 0 から育つので、光の入口の縁は自然に暗くなる（パウダー効果）。
// 単一散乱だけでは、太陽を背にして見る雲の明るさ（ほぼ全反射）がまったく足りず灰色になる。
//   multipleScale：2 次以上の倍率（1 で近似どおり）
float CloudLightScattering(float phase, float opticalDepth, float g, float multipleScale)
{
    float direct = exp(-opticalDepth);
    float diffuseFlux = max(CloudDiffuseTransmittance(opticalDepth, g) - direct, 0);
    return phase * direct + diffuseFlux * (multipleScale / 3.14159265);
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

// Evaluate direct solar radiance before the per-sample finite-disc horizon test.
void CloudSolarBoundaryRadiance(float2 altitude, float3 towardSun, float3 groundSun, float3 automaticToaSun,
                                bool automatic, out float3 bottom, out float3 top)
{
    [branch] if (automatic)
    {
        // The ground can be in the Earth's shadow while a cloud still sees the sun.
        // Never reconstruct the extra-atmospheric source by dividing by ground transmission.
        bottom = automaticToaSun * CelestialAtmosphereTransmission(altitude.x, towardSun);
        top = automaticToaSun * CelestialAtmosphereTransmission(altitude.y, towardSun);
    }
    else
    {
        // Preserve the exposure and hue of manual/legacy environments exactly.
        const float3 groundTransmission = max(CelestialAtmosphereTransmission(0, towardSun), 0.02);
        bottom = groundSun * CelestialAtmosphereTransmission(altitude.x, towardSun) / groundTransmission;
        top = groundSun * CelestialAtmosphereTransmission(altitude.y, towardSun) / groundTransmission;
    }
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
    const bool gaussianMode = CloudUsesGaussian();
    float2 gaussianIntegral = 0;
    [branch] if (gaussianMode)
    {
        gaussianIntegral = CloudGaussianPath(origin, ray, intervals[0]);
        if (gaussianIntegral.x <= 0)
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
    const bool useAutomaticSolar =
        physicalHeights && SkyParameters.x > 0.5 && sunIndex >= 0 && SkySunToaIrradiance.w > 0.5;
    const float3 solarSource = useAutomaticSolar ? SkySunToaIrradiance.rgb : sunRadiance;
    [branch] if (sunVisible && any(solarSource > 0))
    {
        CloudSolarBoundaryRadiance(solarAltitude, sunDirection, sunRadiance, SkySunToaIrradiance.rgb,
                                   useAutomaticSolar, solarBottom, solarTop);
    }
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
    const float4 groundSky = physicalHeights && SkyParameters.x > 0.5 ?
        CloudSkyAmbientLut.Load(int3(kCloudSkyAltitudeCount, 0, 0)) : 0;
    const bool useWorldSky = groundSky.a > 0.5;
    const float discSunWeight = useWorldSky && useAutomaticSolar && nearHorizon ?
        CloudSunDiscSunWeight(sunDirection.y) : 0;
    const bool useDiscSolar = discSunWeight > 0;
    const bool sunLit = any(solarTop > 0) || (useDiscSolar && sunVisible && any(solarSource > 0));
#else
    const bool sunLit = any(solarTop > 0);
#endif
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
    float sunPhase = 0;
    float moonPhase = 0;
    [branch] if (sunLit)
    {
        sunPhase = CloudDiscPhase(ray, sunDirection);
    }
    [branch] if (moonLit)
    {
        moonPhase = CloudDiscPhase(ray, moonDirection);
    }
    // ---- 空と地表からの光（レイ 1 本の間は一定）。雲の中での遮りはサンプルごとに掛ける。
    // 夜空の星明かりと大気光の分（大気 LUT は太陽による散乱だけを含む）。
    const float3 nightSky = float3(0.006, 0.009, 0.016) * saturate(1 - SkyParameters.y);
    float3 skyRadiance = 0, skyIrradianceOverPi;
    [branch] if (SkyParameters.x > 0.5)
    {
        // 物理的な空：画面に描く空と同じ大気 LUT から求める。
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
        [branch] if (useWorldSky)
        {
            skyIrradianceOverPi = groundSky.rgb * max(SkyParameters.z, 0);
        }
        else
#endif
        {
            CloudUpperSkyMoments(sunDirection, skyRadiance, skyIrradianceOverPi);
        }
        skyRadiance += nightSky;
        skyIrradianceOverPi += nightSky; // both normalized moments equal L for an isotropic sky
    }
    else
    {
        // 物理的な空が無効なときは、空の色の設定から近似する。
        float twilight = smoothstep(-0.12, 0.04, sunDirection.y) * (1 - smoothstep(0.04, 0.30, sunDirection.y));
        skyRadiance = lerp(nightSky, max(AtmosphereColor0.rgb, 0) * max(SkyParameters.z, 0) * 0.05, SkyParameters.y);
        skyRadiance = lerp(skyRadiance, float3(0.12, 0.035, 0.018) * max(SkyParameters.z, 0) * 0.05, twilight);
        skyIrradianceOverPi = skyRadiance; // authored fallback has no directional radiance field
    }
    // 地表（アルベド 0.15 のランバート面）の照り返し。地表の日なたの割合は雲に覆われていない割合とする。
    const float groundAlbedo = 0.15;
    const float sunlitGround = 1 - saturate(CloudLayer.z);
    // sunRadiance is already the scene's ground-level normal irradiance; solarBottom is at cloud base.
    const float3 groundRadiance = groundAlbedo * (skyIrradianceOverPi +
        sunRadiance * (saturate(sunDirection.y) * sunlitGround / 3.14159265));
    // 等方位相で上半球（または下半球）から一様な放射輝度 L を受けると、散乱される光は L / 2。
    const float3 skyScattering = 0.5 * skyRadiance * CloudLighting.y;
    const float3 groundScattering = 0.5 * groundRadiance * CloudLighting.y;
    const float diffuseG = CloudTransportAsymmetry();
    // 「雲の多重散乱」の設定値 0.4 を近似どおり（倍率 1）とする。
    const float multipleScale = (CloudSunSampling.z > 0 ? CloudSunSampling.w : 0.4) / 0.4;
    [branch] if (gaussianMode)
    {
        // Exact truncated Beer-Lambert optical depth. Shading is evaluated at
        // a representative point; self-shadow and fog query the same 4D lobes.
        const float d = gaussianIntegral.y;
        const float3 p = origin + ray * d;
        const float height = saturate((p.y - heightBounds.x) / max(heightBounds.y - heightBounds.x, 1e-5));
        const float tau = max(CloudShape.w, 0) * gaussianIntegral.x;
        const float transmission = exp(-tau);
        // Avoid subtraction cancellation for a thin cloud edge.
        const float opacity = tau < 1e-3 ? tau * (1 - .5 * tau) : 1 - transmission;
        float3 light = max(skyScattering + groundScattering, 0);
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
        if (useWorldSky)
        {
            const float h = (p.y - ground) * metersPerUnit;
            light = 0.5 * (CloudSkyAtAltitude(h) * max(SkyParameters.z, 0) + nightSky) * CloudLighting.y +
                    groundScattering;
        }
#endif
        [branch] if (sunLit)
        {
            const float h = (p.y - ground) * metersPerUnit;
            const float sunHeight = nearHorizon ? saturate((h - solarAltitude.x) / max(solarAltitude.y-solarAltitude.x,1e-5))
                                              : height;
            const float visibility = nearHorizon ? CloudSunDiscFraction(h, sunDirection.y) : 1;
            const float sunTau = CloudSunOpticalDepth(p, sunDirection, 2 * CloudSolarRadius) * CloudSunDepthScale();
            light += lerp(solarBottom, solarTop, sunHeight) * visibility *
                     CloudLightScattering(sunPhase, sunTau, diffuseG, multipleScale);
        }
        [branch] if (moonLit)
        {
            const float moonTau = CloudMarchOpticalDepth(p, moonDirection, CloudTrace.x) * CloudShape.w;
            light += lerp(moonBottom, moonTop, height) * CloudLightScattering(moonPhase, moonTau, diffuseG, multipleScale);
        }
        output.Color = float4(max(light, 0) * opacity, transmission);
        output.Depth.y = tau > 1e-6 ? d : CloudTrace.x;
        if (CloudQuality.z == 1)
            output.Color = float4(saturate(gaussianIntegral.x / max(intervals[0].y - intervals[0].x, 1e-6)).xxx, 0);
        else if (CloudQuality.z == 2)
            output.Color = float4(transmission.xxx, 0);
        else if (CloudQuality.z == 3)
            output.Color = float4(light, 0);
        else if (CloudQuality.z == 4)
            output.Color = float4((output.Depth.y / CloudTrace.x).xxx, 0);
        else if (CloudQuality.z == 5)
            output.Color = float4((float(CloudGaussianCount) / 32.).xxx, 0);
        return output;
    }
    // 拡散光の遮蔽を調べる距離。直射光には太陽までの全雲層を使う。
    const float unitsPerMeter = rcp(metersPerUnit);
    const float layerThickness = max(heightBounds.y - heightBounds.x, unitsPerMeter);
    const float lightMarchLength = clamp(layerThickness * 0.6, 50.0 * unitsPerMeter, 3000.0 * unitsPerMeter);
    const float inverseSolarSpan = rcp(max(solarAltitude.y - solarAltitude.x, 1e-5));
    // 太陽方向を詳細込みで積分する手前の距離：遮光格子の高度分割 2 つ分を太陽方向へ進む長さ。
    const float sunGridSliceHeight = (CloudSunGrid.w - CloudSunGrid.z) / max(CloudSunSampling.y, 1);
    const float sunNearDistance = clamp(2 * sunGridSliceHeight / max(sunDirection.y, 0.1),
                                        50.0 * unitsPerMeter, layerThickness);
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
    const bool towardDisc = sunLit && dot(ray, sunDirection) > 0.9998;
    // 粗探索の飛ばし幅は 2 ステップに抑え、雲に当たったら 1 点戻ることで薄い雲底を保ちつつ空の空間を速く進める。
    const bool allowSkipping = !towardDisc && abs(ray.y) >= 0.15;
    // 太陽円盤は高輝度なので、通常の早期終了で残るわずかな透過率も光漏れになる。
    const float cutoff = towardDisc ? 1e-6 : 0.01;
    [loop] for (uint interval = 0; interval < intervalCount; ++interval)
    {
        float intervalStart = intervals[interval].x;
        float intervalLength = intervals[interval].y - intervalStart;
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
        float3 intervalSkyStart = skyScattering, intervalSkyEnd = skyScattering;
        [branch] if (useWorldSky)
        {
            // The height-to-texel division and lookup run once for each end of an occupied
            // interval, not per march step, so gaps do not mix lighting between cloud decks.
            const float startHeight = (origin.y + ray.y * intervalStart - ground) * metersPerUnit;
            const float endHeight = startHeight + ray.y * intervalLength * metersPerUnit;
            const float skyScale = max(SkyParameters.z, 0);
            intervalSkyStart = 0.5 * (CloudSkyAtAltitude(startHeight) * skyScale + nightSky) * CloudLighting.y;
            intervalSkyEnd = 0.5 * (CloudSkyAtAltitude(endHeight) * skyScale + nightSky) * CloudLighting.y;
        }
#endif
        occupiedDistance += intervalLength;
        // 粗い探索では 2 点おきに基本形状を調べ、雲に当たったら未評価の 1 点に戻る。
        // 遠くの薄い雲でも距離の加算誤差でサンプル数が変わらないよう整数で区間をたどる。
        const uint sampleCount = max(CLOUD_VIEW_STEPS, 1u);
        const float fineStep = intervalLength / float(sampleCount);
        uint sampleIndex = 0;
        uint skipped = 0;
        uint cachedIndex = sampleCount;
        float cachedDensity = 0;
        bool fine = !allowSkipping;
        uint emptyRun = 0;
        bool previousWasEmpty = true;
        [loop] while (sampleIndex < sampleCount)
        {
            float distance = intervalStart + (float(sampleIndex) + offset) * fineStep;
            float3 position = origin + ray * distance;
            CloudSampleFootprint = CloudFootprintAtDistance(pixelSpread, distance);
            // 単層は粗探索の上限と詳細を一度で求める。複数層では微小な密度も合算してから判定する。
            const bool probe = !fine && CloudQuality.z != 3;
            const bool detail = !probe || CloudQuality.w <= 1;
            float2 densities = cachedDensity;
            [branch] if (sampleIndex != cachedIndex)
            {
                densities = CloudDensityPair(position, detail, probe && detail);
            }
            if (!fine)
            {
                // ステップ数表示は従来どおり、探索と積分の論理ステップを数える。
                ++steps;
                if (densities.x < kCloudViewDensityThreshold && CloudQuality.z != 3)
                {
                    previousWasEmpty = true;
                    // 次の探索点が区間外なら、戻る機会がないので残りを順に調べる。
                    if (sampleIndex + 2 >= sampleCount)
                    {
                        fine = true;
                        ++sampleIndex;
                        continue;
                    }
                    sampleIndex += 2;
                    skipped = 1;
                    continue;
                }
                // 実際に飛ばした 1 点だけを戻す。細かい探索から切り替えた直後は再評価しない。
                fine = true;
                emptyRun = 0;
                if (skipped != 0 || !detail)
                {
                    if (detail)
                    {
                        cachedIndex = sampleIndex;
                        cachedDensity = densities.y;
                    }
                    sampleIndex -= skipped;
                    skipped = 0;
                    continue;
                }
            }
            ++steps;
            float density = densities.y;
            if (density < kCloudViewDensityThreshold && CloudQuality.z != 3)
            {
                previousWasEmpty = true;
                // 連続して空なら粗い探索へ戻る
                if (++emptyRun >= 4 && allowSkipping)
                {
                    fine = false;
                }
                ++sampleIndex;
                continue;
            }
            emptyRun = 0;

#ifndef CLOUD_MAX_SUBSTEPS
#define CLOUD_MAX_SUBSTEPS 4u
#endif
            // 下から見上げたとき等に 1 ステップの光学的厚さ τ が大きくなると、
            // 雲表面の薄い層を飛ばして水平スライス状の縞模様（等高線影）になる。
            // 表面への侵入ステップと高光学厚さステップを適応的にサブ分割して密度と透過率を連続積分し、
            // 重い太陽光・環境光の評価はステップ内の不透明度加重重心で 1 回だけ行う。
            const float coarseTau = density * extinction * fineStep;
            uint subSteps = 1u;
            float subSpanStart = intervalStart + float(sampleIndex) * fineStep;
            float subSpanLength = fineStep;
            if (CloudQuality.z != 3 && CLOUD_MAX_SUBSTEPS > 1u && (previousWasEmpty || coarseTau > 0.45))
            {
                uint desiredSubSteps = (uint)ceil(coarseTau / 0.45);
                if (previousWasEmpty)
                {
                    desiredSubSteps = max(desiredSubSteps, 2u);
                }
                subSteps = clamp(desiredSubSteps, 2u, CLOUD_MAX_SUBSTEPS);
                if (previousWasEmpty && sampleIndex > 0u)
                {
                    // 直前の空サンプルと現在ヒット点の間にある雲表面の立ち上がりを含めて積分する。
                    subSpanStart = max(intervalStart, distance - fineStep);
                    subSpanLength = (intervalStart + float(sampleIndex + 1u) * fineStep) - subSpanStart;
                    subSteps = clamp(max(subSteps, 3u), 2u, CLOUD_MAX_SUBSTEPS);
                }
            }
            previousWasEmpty = false;

            const float subStepLength = subSpanLength / float(subSteps);
            float stepWeightSum = 0.0;
            float stepWeightedDistance = 0.0;
            [loop] for (uint subIndex = 0u; subIndex < subSteps; ++subIndex)
            {
                float subDistance = distance;
                float subDensity = density;
                if (subSteps > 1u)
                {
                    // サブ区間内でもフレームごとの位相を少しずらし、残差の段差を時間蓄積で完全に消す。
                    float subOffset = frac(offset + float(subIndex) * 0.61803399);
                    subDistance = subSpanStart + (float(subIndex) + lerp(0.5, subOffset, 0.35 * CloudLighting.w)) * subStepLength;
                    float3 subPosition = origin + ray * subDistance;
                    CloudSampleFootprint = CloudFootprintAtDistance(pixelSpread, subDistance);
                    subDensity = CloudDensityPair(subPosition, true, false).y;
                    if (subDensity < kCloudViewDensityThreshold)
                    {
                        continue;
                    }
                }

                // ---- ステップ内の解析積分（散乱アルベド 1）：ステップ長が変わっても明るさが変わらない
                float tau = subDensity * extinction * subStepLength;
                float sampleT = exp(-tau);
                float weight = transmittance * (1 - sampleT);
                densityIntegral += subDensity * subStepLength;
                // 密度の評価位置はジッターさせても、再投影用の距離には区間の重心を使う。
                float depthFraction = CloudSegmentCentroid(tau, sampleT);
                float subSegmentStart = subSpanStart + float(subIndex) * subStepLength;
                float centroidDistance = subSegmentStart + depthFraction * subStepLength;
                weightedDepth += centroidDistance * weight;
                depthWeight += weight;
                stepWeightSum += weight;
                stepWeightedDistance += centroidDistance * weight;
                transmittance *= sampleT;
                if (transmittance < cutoff)
                {
                    break;
                }
            }

            if (stepWeightSum > 0.0 || CloudQuality.z == 3)
            {
                float lightingDistance = (subSteps > 1u && stepWeightSum > 0.0)
                    ? (stepWeightedDistance / stepWeightSum)
                    : distance;
                float3 lightingPosition = origin + ray * lightingDistance;
                CloudSampleFootprint = CloudFootprintAtDistance(pixelSpread, lightingDistance);

                float heightFraction = saturate((lightingPosition.y - heightBounds.x) / layerThickness);
                float3 solarIncident = 0;
                float3 moonIncident = 0;

                // 光マーチで光学的厚さを求め、散乱される光に変える。
                float sunLight = 0;
                float moonLight = 0;
                [branch] if (sunLit)
                {
                    float solarFraction = heightFraction;
                    float visibleDisc = 1;
                    [branch] if (nearHorizon)
                    {
                        float h = (lightingPosition.y - ground) * metersPerUnit;
                        solarFraction = saturate((h - solarAltitude.x) * inverseSolarSpan);
                        visibleDisc = CloudSunDiscFraction(h, sunDirection.y);
                    }
                    solarIncident = lerp(solarBottom, solarTop, solarFraction) * visibleDisc;
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
                    [branch] if (useDiscSolar && visibleDisc > 0)
                    {
                        const float h = (lightingPosition.y - ground) * metersPerUnit;
                        const float x = CloudSunDiscHorizonImmersion(h, sunDirection.y);
                        [branch] if (x > -1 && x < kCloudSunDiscFadeEnd && CloudSunDiscInAtmosphere(h))
                        {
                            const float u = ((x + 1) * ((kCloudSunDiscCount - 1.0) / (kCloudSunDiscFadeEnd + 1)) +
                                             0.5) / kCloudSunDiscCount;
                            const float3 disc = CloudSkyAmbientLut.SampleLevel(SkyLutSampler, float2(u, 0.75), 0).rgb;
                            const float weight = discSunWeight * CloudSunDiscImmersionWeight(x);
                            solarIncident = lerp(solarIncident, solarSource * disc * visibleDisc, weight);
                        }
                    }
#endif
                    float nearDepth;
                    float sunDepth = CloudSunOpticalDepthSplit(lightingPosition, sunDirection, sunNearDistance,
                                                               2 * CloudSolarRadius, nearDepth) * CloudSunDepthScale();
                    // パウダー効果の強調：光の入口の縁で、多重散乱をさらに弱める（設定で 0 なら近似どおり）。
                    float buildUp = 1 - exp(-2 * nearDepth * CloudSunDepthScale());
                    float sunMultiple = multipleScale * lerp(1, buildUp, saturate(CloudLighting.z));
                    sunLight = CloudLightScattering(sunPhase, sunDepth, diffuseG, sunMultiple);
                }
                [branch] if (moonLit)
                {
                    moonIncident = lerp(moonBottom, moonTop, heightFraction);
                    float moonDepth = CloudMarchOpticalDepth(lightingPosition, moonDirection, lightMarchLength) * extinction;
                    moonLight = CloudLightScattering(moonPhase, moonDepth, diffuseG, multipleScale);
                }
                // 空の光は真上の雲を、地表の照り返しは真下の雲を通って届く。
                // 局所距離に制限しつつ横方向からの空の回り込みを残し、雲底が暗い灰色へ極端に二層分離するのを防ぐ。
                float aboveDistance = min(max(heightBounds.y - lightingPosition.y, 0), lightMarchLength);
                float belowDistance = min(max(lightingPosition.y - heightBounds.x, 0), lightMarchLength);
#ifdef CLOUD_SIMPLE_AMBIENT
                float aboveDensity = CloudDensityLod(lightingPosition + float3(0, aboveDistance * 0.45, 0), false);
                float belowDensity = density * 0.5;
#else
                float aboveDensity = CloudDensityLod(lightingPosition + float3(0, aboveDistance * 0.45, 0), false);
                float belowDensity = CloudDensityLod(lightingPosition - float3(0, belowDistance * 0.5, 0), false);
#endif
                float2 diffuseDepth = float2(aboveDensity * aboveDistance, belowDensity * belowDistance) * extinction;
                [branch] if (CloudUsesSimulation())
                {
                    diffuseDepth *= CloudSimulationVertical.w; // 「上の雲による空の光の遮り」の強さ
                }
                float3 sampleSkyScattering = skyScattering;
#ifdef CLOUD_USE_SKY_AMBIENT_LUT
                float intervalProgress = saturate((lightingDistance - intervalStart) / max(intervalLength, 1e-5));
                sampleSkyScattering = lerp(intervalSkyStart, intervalSkyEnd, intervalProgress);
#endif
                float skyVisibility = lerp(0.18, 1.0, CloudDiffuseTransmittance(diffuseDepth.x, diffuseG));
                float groundVisibility = CloudDiffuseTransmittance(diffuseDepth.y, diffuseG);
                float3 ambientSample = sampleSkyScattering * skyVisibility + groundScattering * groundVisibility;
                float3 lighting = solarIncident * sunLight + moonIncident * moonLight + ambientSample;

                scattering += stepWeightSum * lighting;
                debugLighting += lighting;
            }
            ++sampleIndex;
            if (transmittance < cutoff)
            {
                break;
            }
        }
        if (transmittance < cutoff)
        {
            break;
        }
    }
    output.Color = float4(scattering, transmittance < cutoff ? 0 : transmittance);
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
