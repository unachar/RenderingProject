// 反射は画面より粗くてよいので、細かいステップを画面の半分にする（最低 32）。
#define CLOUD_VIEW_STEPS max(CloudQuality.x / 2u, 32u)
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
    // 1 ワールド単位の距離で 1 テクセルが覆う幅（詳細ノイズのフィルター用。正投影のカメラでも始点は共通）。
    const float3 neighborRay = CloudPanoramaDirection(uv + float2(1.0f / kCloudPanoramaSize, 0.0f));
    const float texelSpread = length(neighborRay - ray);
    const float3 origin = PPCameraPos.xyz;
    const CloudOutput cloud = MarchCloudRay(origin, ray, CloudTrace.x, float2(texelSpread, 0), float2(texel), true);
    const float4 withMedia = ApplyMediaInFrontOfCloudRay(cloud.Color, origin, ray, cloud.Depth.y);
    return float4(withMedia.rgb, 1.0f - withMedia.a);
}
