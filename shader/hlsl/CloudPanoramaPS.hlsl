// 反射は水面で揺らいでぼけ、毎フレーム時間方向にブレンドするため、画面の雲より粗くてよい。
// 細かいステップは 12〜20、太陽方向の近距離積分は 2 ステップ、サブ分割は 1、環境光は 1 サンプルにする。
#define CLOUD_VIEW_STEPS clamp(CloudQuality.x / 5u, 12u, 20u)
#define CLOUD_SUN_NEAR_STEPS min(CloudQuality.y, 2u)
#define CLOUD_SUN_NEAR_STEPS_MIN 2u
#define CLOUD_MAX_SUBSTEPS 1u
#define CLOUD_SIMPLE_AMBIENT 1
#define CLOUD_SUN_VOLUME_REGISTER t37
#define CLOUD_USE_SKY_AMBIENT_LUT 1
#include "CloudCommon.hlsli"
#include "CloudMediaInFront.hlsli"
#include "CloudPanorama.hlsli"

// 反射用の雲パノラマ（CloudPanorama.hlsli の八面体マップ）を作る。
// 画面の雲と同じ MarchCloudRay と、雲の手前の霧・かすみ（ApplyMediaInFrontOfCloudRay）を使うので、
// 反射に映る雲は画面の雲と形・明るさが揃う。雲は数 km 先にあるため、始点はカメラ位置で代表する。
// 毎フレーム全テクセルを作り直す。テクセルごとに更新の時刻をずらすと、風で動く雲の縁が縞になるため。
// ステップの開始位置はフレームごとに変え（animated）、CloudRenderer が前フレームの値と半々に混ぜてノイズを均す。
float4 main(PSInputPostProcess input) : SV_Target0
{
    if (CloudQuality.z != 0)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f); // デバッグ表示中は反射に雲を入れない
    }
    const uint2 texel = uint2(input.Position.xy);
    const float2 uv = (float2(texel) + 0.5f) / kCloudPanoramaSize;
    const float3 ray = CloudPanoramaDirection(uv);
    const float3 origin = PPCameraPos.xyz;
    // カメラが雲底より下にあるとき、下向きのレイ（八面体マップの下半球 50%）は雲層に交差しない。
    const float2 cloudBounds = CloudHeightBounds();
    if (origin.y < cloudBounds.x && ray.y <= 0.0f)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    // 1 ワールド単位の距離で 1 テクセルが覆う幅（詳細ノイズのフィルター用。正投影のカメラでも始点は共通）。
    const float3 neighborRay = CloudPanoramaDirection(uv + float2(1.0f / kCloudPanoramaSize, 0.0f));
    const float texelSpread = length(neighborRay - ray);
    const CloudOutput cloud = MarchCloudRay(origin, ray, CloudTrace.x, float2(texelSpread, 0), float2(texel), true);
    if (cloud.Color.a >= 0.9995f)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    const float4 withMedia = ApplyMediaInFrontOfCloudRay(cloud.Color, origin, ray, cloud.Depth.y, true);
    return CloudTargetColor(float4(withMedia.rgb, 1.0f - withMedia.a));
}
