// 太陽光線ごとに雲頂からの光学的厚さを記録する。境界 0 は常に直射光。
#define CLOUD_MEDIUM_NO_SCENE_LIGHTS
#include "CloudMedium.hlsli"

RWTexture3D<float> SunDepth : register(u0);

// 今回書く 8 行ごとのブロック：RowPhase 番目から RowStride おき（CloudRenderer が数フレームに分けて更新する）。
cbuffer CloudSunUpdate : register(b10)
{
    uint RowStride;
    uint RowPhase;
};

[numthreads(8, 8, 1)]
void main(uint3 groupId : SV_GroupID, uint3 groupThread : SV_GroupThreadID)
{
    const uint2 id = uint2(groupId.x * 8 + groupThread.x, (groupId.y * RowStride + RowPhase) * 8 + groupThread.y);
    const uint resolution = (uint)CloudSunSampling.x;
    const uint slices = (uint)CloudSunSampling.y;
    if (any(id.xy >= resolution))
        return;

    float2 offset = (id.xy + 0.5) / resolution - 0.5;
    float2 denominator = 1 - 2 * abs(offset);
    float2 base = CloudSunGrid.xy + offset * CloudSunLight.z / denominator;
    float dy = (CloudSunGrid.w - CloudSunGrid.z) / slices;
    float distancePerHeight = length(float3(CloudSunLight.xy, 1));
    CloudSampleFootprint = CloudSunLight.z / (resolution * denominator.x * denominator.y);
    float tau = 0;
    SunDepth[uint3(id.xy, 0)] = 0;
    [loop] for (uint slice = 0; slice < slices; ++slice)
    {
        float upper = CloudSunGrid.w - dy * slice;
        float lower = CloudSunGrid.w - dy * (slice + 1);
        // 薄い独立層を一つの格子の中でも飛び越さない。重なりは各層の消散係数を足す。
        [loop] for (uint index = 0; index < CloudQuality.w; ++index)
        {
            CloudLayerParameters layer = GetCloudLayer(index);
            float lo = max(lower, layer.Layer.x);
            float hi = min(upper, layer.Layer.y);
            if (hi > lo && layer.Layer.z > 0 && layer.Layer.w > 0)
            {
                float y = (lo + hi) * 0.5;
                float2 xz = base + (y - CloudSunGrid.z) * CloudSunLight.xy;
                float rho = CloudLayerDensity(float3(xz.x, y, xz.y), layer, index);
                tau += rho * (hi - lo) * distancePerHeight * CloudShape.w;
            }
        }
        SunDepth[uint3(id.xy, slice + 1)] = min(tau, 256.0);
    }
}
