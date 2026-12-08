#include "CloudCommon.hlsli"
// 大気 LUT（ルート引数 10：t40/t41 と遠景のかすみの t40 space1、クランプサンプラー s4）。
// 雲の手前の高さフォグと大気のかすみに使う。
#define SKY_LUT 1
#define SKY_LUT_SCATTER_REGISTER t40
#define SKY_LUT_TRANSMISSION_REGISTER t41
#define SKY_LUT_SAMPLER_REGISTER s4
#include "SkyAtmosphere.hlsli"
#include "HeightFogSky.hlsli"

// 雲の手前にある霧とかすみを雲に掛ける。
//   合成先のシーンには、空の背景まで積分した霧とかすみ（Sn_far, Tn_far）がすでに入っている。
//   雲までの媒質を（Sn, Tn）、雲を（S_c, T_c）とすると、正しい結果は
//     Sn + Tn · (S_c + T_c · 雲の奥)  =  [Tn · S_c + Sn · (1 - T_c)] + T_c · 合成先
//   となり、ブレンド（ONE, SRC_ALPHA）のまま、出力の rgb を置き換えるだけで済む（合成先 = Sn + Tn · 雲の奥）。
//   雲より手前でフロクセルフォグが積分する範囲（HeightFogParams4.y）は、その合成に任せる。
float4 ApplyMediaInFrontOfCloud(float4 cloud, float2 uv, float cloudDistance)
{
    // CloudQuality.z > 0 はデバッグ表示（ノイズや密度の可視化）なので、そのまま出す。
    [branch] if (cloud.a >= 0.999f || CloudQuality.z > 0 || (!HeightFogEnabled() && HeightFogParams2.z <= 0.0f))
    {
        return cloud;
    }
    float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    float3 viewDir = normalize(ReconstructPostProcessViewRayCommon(uv));

    float3 fogScattering = float3(0.0f, 0.0f, 0.0f);
    float fogTransmittance = 1.0f;
    if (HeightFogEnabled())
    {
        float start = min(HeightFogParams4.y, cloudDistance);
        HeightFogRayLighting lighting = HeightFogPrepareRayLighting(origin, viewDir);
        HeightFogIntegrateAnalytic(lighting, origin + viewDir * start, viewDir, cloudDistance - start, fogScattering,
                                   fogTransmittance);
    }
    float4 media = CombineHeightFogAndAerial(fogScattering, fogTransmittance,
                                             SampleAerialPerspective(viewDir, cloudDistance));
    float cloudOpacity = 1.0f - cloud.a;
    return float4(media.a * cloud.rgb + media.rgb * cloudOpacity, cloud.a);
}

float4 main(PSInputPostProcess input) : SV_Target0
{
    float distance = SceneRayDistance(input.TexCoord);
    float2 position = input.TexCoord * CloudExtent.zw - 0.5;
    int2 origin = int2(floor(position));
    float2 fraction = frac(position);
    float4 cloud = 0;
    float cloudDistance = 0;
    float totalWeight = 0;
    [unroll] for (int y = 0; y < 2; ++y)
    {
        [unroll] for (int x = 0; x < 2; ++x)
        {
            int2 coord = clamp(origin + int2(x, y), int2(0, 0), int2(CloudExtent.zw) - 1);
            float2 depths = CloudDepth.Load(int3(coord, 0));
            float sceneDistance = depths.x;
            float difference = abs(sceneDistance - distance);
            float tolerance = max(0.1, distance * 0.02);
            float depthWeight = exp(-difference / tolerance);
            // 前景と背景の互換性のないサンプルを完全に除外する。
            if (difference > tolerance * 4)
            {
                depthWeight = 0;
            }
            float2 bilinear = lerp(1 - fraction, fraction, float2(x, y));
            float weight = bilinear.x * bilinear.y * depthWeight;
            cloud += CloudScatteringTransmittance.Load(int3(coord, 0)) * weight;
            cloudDistance += depths.y * weight;
            totalWeight += weight;
        }
    }
    if (totalWeight < 0.0001)
    {
        CloudOutput fallback = MarchCloud(input.TexCoord, input.Position.xy, false);
        return ApplyMediaInFrontOfCloud(fallback.Color, input.TexCoord, fallback.Depth.y);
    }
    return ApplyMediaInFrontOfCloud(cloud / totalWeight, input.TexCoord, cloudDistance / totalWeight);
}
