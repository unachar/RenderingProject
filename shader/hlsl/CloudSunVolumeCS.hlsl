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
    // 単一領域では太陽光線を XZ の境界で切る。中点だけの内外判定では、斜めにかすめる
    // 雲を飛び越したり、領域外まで 1 スライス分遮光したりする。パラメータは雲底からの高さ。
    float2 column = CloudSunGrid.zw;
    uint layerCount = CloudQuality.w;
    [branch] if (CloudSimulation.w > 1.5)
    {
        float2 span = float2(0, CloudSunGrid.w - CloudSunGrid.z);
        span = ClipCloudSimulationAxis(span, base.x, CloudSunLight.x,
                                       float2(CloudSimulation.x, -CloudSimulation.x), false);
        span = ClipCloudSimulationAxis(span, base.y, CloudSunLight.y,
                                       float2(CloudSimulation.y, -CloudSimulation.y), false);
        column = CloudSunGrid.z + span;
        if (span.y <= span.x)
            layerCount = 0; // 前フレームの影が残らないよう全境界に 0 を書く。
    }

    float tau = 0;
    SunDepth[uint3(id.xy, 0)] = 0;
    [loop] for (uint slice = 0; slice < slices; ++slice)
    {
        // 空の列や消散が飽和した列でも、前回の影が残らないよう全境界を上書きする。
        [branch] if (layerCount != 0)
        {
            float upper = min(column.y, CloudSunGrid.w - dy * slice);
            float lower = max(column.x, CloudSunGrid.w - dy * (slice + 1));
            // 薄い独立層を一つの格子の中でも飛び越さない。重なりは各層の消散係数を足す。
            const uint overlappingLayers = upper > lower ? layerCount : 0;
            [loop] for (uint index = 0; index < overlappingLayers; ++index)
            {
                CloudLayerParameters layer = GetCloudLayer(index);
                float lo = max(lower, layer.Layer.x);
                float hi = min(upper, layer.Layer.y);
                if (hi > lo && layer.Layer.z > 0 && layer.Layer.w > 0)
                {
                    // A single height slice can span many cloud features at sunset.
                    float bins = clamp(distancePerHeight * 0.25, 1.0, 6.0);
                    float previous = lo;
                    [loop] for (uint j = 0; j < (uint)ceil(bins); ++j)
                    {
                        float next = lerp(lo, hi, min((j + 1) / bins, 1.0));
                        float y = (previous + next) * 0.5;
                        float2 xz = base + (y - CloudSunGrid.z) * CloudSunLight.xy;
                        float rho = CloudRaymarchLayerDensity(float3(xz.x, y, xz.y), layer, index);
                        tau += rho * (next - previous) * distancePerHeight * CloudShape.w;
                        previous = next;
                    }
                }
            }
            // 次の区間の上端は今の下端以下。領域を抜けたら下方の積分値は変わらない。
            if (tau >= 256.0 || lower <= column.x)
                layerCount = 0;
            tau = min(tau, 256.0);
        }
        SunDepth[uint3(id.xy, slice + 1)] = tau;
    }
}
