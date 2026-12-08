#include "CloudCommon.hlsli"
#include "CloudMediaInFront.hlsli"

// 画面のピクセル（uv）の視線で、雲の手前にある霧とかすみを雲に掛ける（CloudMediaInFront.hlsli を参照）。
float4 ApplyMediaInFrontOfCloud(float4 cloud, float2 uv, float cloudDistance)
{
    float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    float3 viewDir = normalize(ReconstructPostProcessViewRayCommon(uv));
    return ApplyMediaInFrontOfCloudRay(cloud, origin, viewDir, cloudDistance);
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
