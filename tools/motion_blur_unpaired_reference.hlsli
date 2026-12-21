// Pre-pairing oracle: one independent color/depth/optional velocity read for every tap.
float4 ResolvePixel(uint3 id)
{
    if (any(id.xy >= Extent.xy))
    {
        return 0;
    }
    float4 center = PostA[id.xy];
    float3 color = center.rgb;
    if (Features.z != 0)
    {
        float2 velocity = SceneVelocity[id.xy].zw * Extent.xy * MotionBlurParams.x; // ピクセル単位
        float velocityLength = sqrt(dot(velocity, velocity));
        if (velocityLength > 0.5f)
        {
            velocity *= min(velocityLength, MotionBlurParams.y) / velocityLength;
            float centerDepth = SceneDepth[id.xy];
            uint samples = (uint)MotionBlurParams.z;
            float offset = Hash(id.x * 3u + id.y * 7919u + Extent.z) - 0.5f;
            float3 sum = color;
            float weightSum = 1;
            [loop] for (uint index = 0; index < samples; ++index)
            {
                float t = ((index + 0.5f + offset) / samples) - 0.5f;
                int2 samplePixel = clamp(int2(id.xy + velocity * t), 0, int2(Extent.xy) - 1);
                float sampleDepth = SceneDepth[samplePixel];
                // 背景のサンプルは常に加算する。前景のサンプルはこのピクセルに届くほど
                // 移動した場合だけ加算し、静止した前景が引き伸ばされるのを防ぐ。
                bool behind = sampleDepth <= centerDepth + 0.00002f;
                float weight = 1;
                [branch] if (!behind)
                {
                    float2 sampleVelocity = SceneVelocity[samplePixel].zw * Extent.xy * MotionBlurParams.x;
                    float reach = sqrt(dot(sampleVelocity, sampleVelocity)) * 0.5f;
                    float dist = abs(t) * velocityLength;
                    weight = saturate(reach - dist + 1);
                }
                sum += PostA[samplePixel].rgb * weight;
                weightSum += weight;
            }
            color = sum / weightSum;
        }
    }
    return float4(color * CurrentExposure(id.xy, color), center.a);
}
