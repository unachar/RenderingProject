#include "CloudCommon.hlsli"
#include "CloudMediaInFront.hlsli"
#include "CloudPanorama.hlsli"

// 反射用の雲パノラマ（CloudPanorama.hlsli の八面体マップ）を作る。
// 画面の雲と同じ MarchCloudRay と、雲の手前の霧・かすみ（ApplyMediaInFrontOfCloudRay）を使うので、
// 反射に映る雲は画面の雲と形・明るさが揃う。雲は数 km 先にあるため、始点はカメラ位置で代表する。
// 負荷を抑えるため、1 フレームで 2×2 のうち 1 テクセルだけを更新し（4 フレームで一巡）、残りは discard して
// 前フレームまでの値を残す。雲の動きは遅いので、4 フレームの更新遅れは反射の中では見えない。
float4 main(PSInputPostProcess input) : SV_Target0
{
    const uint2 texel = uint2(input.Position.xy);
    const uint phase = (uint)CloudTemporal.x & 3u;
    const uint texelPhase = (texel.x & 1u) | ((texel.y & 1u) << 1);
    if (texelPhase != phase)
    {
        discard;
    }
    if (CloudQuality.z != 0)
    {
        return float4(0.0f, 0.0f, 0.0f, 0.0f); // デバッグ表示中は反射に雲を入れない
    }
    const float2 uv = (float2(texel) + 0.5f) / kCloudPanoramaSize;
    const float3 ray = CloudPanoramaDirection(uv);
    // 1 ワールド単位の距離で 1 テクセルが覆う幅（詳細ノイズのフィルター用。画面の pixelSpread と同じ意味）。
    const float3 neighborRay = CloudPanoramaDirection(uv + float2(1.0f / kCloudPanoramaSize, 0.0f));
    const float texelSpread = length(neighborRay - ray);
    const float3 origin = PPCameraPos.xyz;
    const CloudOutput cloud = MarchCloudRay(origin, ray, CloudTrace.x, texelSpread, float2(texel), false);
    const float4 withMedia = ApplyMediaInFrontOfCloudRay(cloud.Color, origin, ray, cloud.Depth.y);
    return float4(withMedia.rgb, 1.0f - withMedia.a);
}
