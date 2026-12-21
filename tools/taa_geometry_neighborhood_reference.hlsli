// Pre-optimization TAA neighborhood and velocity choice (both real and null inputs).
    const float3 current = RgbToYCoCg(currentRgb);
    float3 moment1 = 0.0f;
    float3 moment2 = 0.0f;
    float closestDepth = -1.0f;
    int2 closestPixel = pixel;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 neighbor = clamp(pixel + int2(x, y), int2(0, 0), maxPixel);
            // Unrolling folds this choice; preserve tap order and still test center depth.
            const float3 sampleColor = (x == 0 && y == 0)
                                           ? current
                                           : RgbToYCoCg(CurrentColor.Load(int3(neighbor, 0)).rgb);
            moment1 += sampleColor;
            moment2 += sampleColor * sampleColor;
            const float depth = DepthBuffer.Load(int3(neighbor, 0));
            if (depth > closestDepth)
            {
                closestDepth = depth;
                closestPixel = neighbor;
            }
        }
    }
    const float3 mean = moment1 / 9.0f;
    const float3 sigma = sqrt(max(moment2 / 9.0f - mean * mean, 0.0f));

    // ---- 履歴
    const int2 velocityPixel = TaaVelocityPixel(closestPixel, uint2(maxPixel + 1), velocityExtent);
    const float2 velocity = VelocityBuffer.Load(int3(velocityPixel, 0)).ba;
