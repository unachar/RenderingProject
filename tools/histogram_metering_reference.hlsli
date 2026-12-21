// Unmodified one-sample-per-lane production histogram; differential oracle.
[numthreads(16, 16, 1)]
void HistogramBuild(uint3 id : SV_DispatchThreadID, uint index : SV_GroupIndex, uint3 group : SV_GroupID)
{
    if (index < kHistogramBins)
    {
        SharedHistogram[index] = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    // 平均の計算には半解像度で十分で、アトミック演算の回数も半減する。
    uint2 pixel = id.xy * 2;
    if (all(pixel < Extent.xy))
    {
        float luminance = dot(PostA[pixel].rgb, float3(0.2126f, 0.7152f, 0.0722f));
        uint bin = 0;
        if (luminance > 0.000001f)
        {
            float normalized = saturate((log2(luminance) - ExposureParams.x) / ExposureParams.y);
            bin = 1 + (uint)(normalized * (kHistogramBins - 2));
        }
        InterlockedAdd(SharedHistogram[bin], 1);
    }
    GroupMemoryBarrierWithGroupSync();
    if (index < kHistogramBins && SharedHistogram[index] != 0)
    {
        InterlockedAdd(Histogram[index], SharedHistogram[index]);
    }
    if (index == 0 && LocalExposureParams.z > 0.0f)
    {
        StoreLocalExposureTile(group.xy);
    }
}
