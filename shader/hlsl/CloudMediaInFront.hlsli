#ifndef CLOUD_MEDIA_IN_FRONT_HLSLI
#define CLOUD_MEDIA_IN_FRONT_HLSLI
// CloudCommon.hlsli の後に読み込む。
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
// origin と viewDir は視線の始点と単位方向。画面の合成と反射用パノラマ（CloudPanoramaPS）で共有する。
float4 ApplyMediaInFrontOfCloudRay(float4 cloud, float3 origin, float3 viewDir, float cloudDistance)
{
    // CloudQuality.z > 0 はデバッグ表示（ノイズや密度の可視化）なので、そのまま出す。
    [branch] if (cloud.a >= 0.999f || CloudQuality.z > 0 || (!HeightFogEnabled() && HeightFogParams2.z <= 0.0f))
    {
        return cloud;
    }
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
#endif
