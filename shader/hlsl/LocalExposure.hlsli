#ifndef LOCAL_EXPOSURE_HLSLI
#define LOCAL_EXPOSURE_HLSLI

// HistogramBuild samples every other pixel. One 16x16 group therefore meters a
// 32x32 region. Keep the guide after the four global floats in ExposureState:
// the histogram itself may alias PostB before Resolve starts.
void StoreLocalExposureTile(uint2 tile)
{
    uint count = 0;
    uint moment = 0;
    [loop] for (uint bin = 1; bin < kHistogramBins; ++bin)
    {
        uint samples = SharedHistogram[bin];
        count += samples;
        moment += samples * bin;
    }
    float meanBin = float(moment) / max(count, 1u);
    float logY = ExposureParams.x + (meanBin - 0.5f) * (ExposureParams.y / (kHistogramBins - 2));
    // Empty (black) tiles must not steer the reconstruction of an adjacent pixel.
    ExposureState[4 + tile.y * uint(LocalExposureParams.x) + tile.x] = count > 0 ? logY : -32.0f;
}

// Four bilinear neighbors in log luminance. Return rejected weight to the center
// instead of normalizing an arbitrarily small cross-edge contribution. This
// keeps thin bright lines and windows from creating halos over dark surfaces.
float EvaluateLocalExposure(uint2 pixel, float3 color)
{
    float luminance = dot(color, float3(0.2126f, 0.7152f, 0.0722f));
    float center = clamp(log2(max(luminance, 1e-6f)), ExposureParams.x, ExposureParams.x + ExposureParams.y);
    float2 grid = (float2(pixel) + 0.5f) / 32.0f - 0.5f;
    int2 last = int2(LocalExposureParams.xy) - 1;
    uint2 lo = uint2(clamp(int2(floor(grid)), 0, last));
    uint2 hi = uint2(clamp(int2(floor(grid)) + 1, 0, last));
    uint2 rows = 4 + uint2(lo.y, hi.y) * uint(LocalExposureParams.x);
    float4 guide = float4(ExposureState[rows.x + lo.x], ExposureState[rows.x + hi.x],
                          ExposureState[rows.y + lo.x], ExposureState[rows.y + hi.x]);
    float2 f = frac(grid);
    float4 spatial = float4(1 - f.x, f.x, 1 - f.x, f.x) * float4(1 - f.y, 1 - f.y, f.y, f.y);
    float4 delta = guide - center;
    float4 range = saturate(1.0f - delta * delta / (1.5f * 1.5f));
    float base = center + dot(spatial, delta * range * range);

    // A half-stop dead band absorbs bin quantization. Limit the gain to a
    // single stop, applied equally to RGB (never to alpha or the meter).
    float diff = ExposureState[3] - base;
    float ev = sign(diff) * saturate((abs(diff) - 0.5f) * 0.25f);
    return exp2(ev * LocalExposureParams.z);
}

float LocalExposureGain(uint2 pixel, float3 color)
{
    float gain = 1.0f;
    [branch] if (LocalExposureParams.z > 0.0f)
    {
        gain = EvaluateLocalExposure(pixel, color);
    }
    return gain;
}

#endif
