#include "UnifiedFieldOpticalFroxel.hlsli"

// Separate opt-in preview only. No engine GBuffer, renderer histories, cloud
// lighting, exposure or denoiser resources. ABI is eight 16-byte vectors.
cbuffer UnifiedOpticalPreviewParams : register(b0)
{
    float4 PreviewEyePerspective;  // local metres; w=0 orthographic, or 1/framingDistance for perspective
    float4 PreviewRightHalfWidth;  // local camera basis; w=half image width in metres
    float4 PreviewUpHalfHeight;    // local camera basis; w=half image height in metres
    float4 PreviewForwardDepth;    // local camera basis; w=max distance along ray in metres
    float4 PreviewBoundsMin;       // local metres and pad
    float4 PreviewBoundsMax;
    uint4 PreviewShapeEnabled;     // x/y/z RGBA16F dimensions, w=1 only when explicitly opted in
    uint4 PreviewExtentSteps;      // width/height/step budget/pad
};

#ifdef UNIFIED_OPTICAL_PREVIEW_PACKED_TEST
StructuredBuffer<uint2> PreviewAuthored : register(t0);
RWStructuredBuffer<float4> PreviewOutput : register(u0);
#else
Texture3D<float4> PreviewAuthored : register(t0);
#ifdef UNIFIED_OPTICAL_PREVIEW_VULKAN_IMAGE_TEST
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> PreviewOutput : register(u0);
SamplerState PreviewLinearClamp : register(s0);
#endif

static const uint2 PreviewPixelLimit = uint2(128u, 80u);
static const uint PreviewSampleLimit = 64u;
static const float PreviewMetreLimit = 1000000.0f;
static const float4 PreviewVacuum = float4(0, 0, 0, 1);

void PreviewStore(uint2 pixel, uint index, float4 optical)
{
#ifdef UNIFIED_OPTICAL_PREVIEW_PACKED_TEST
    uint count, stride;
    PreviewOutput.GetDimensions(count, stride);
    if (index < count && stride == 16u)
        PreviewOutput[index] = optical;
#else
    uint2 extent;
    PreviewOutput.GetDimensions(extent.x, extent.y);
    if (all(pixel < extent))
        PreviewOutput[pixel] = optical;
#endif
}

bool PreviewShapeValid(uint3 shape)
{
    if (any(shape < 2u) || any(shape > 64u))
        return false;
#ifdef UNIFIED_OPTICAL_PREVIEW_PACKED_TEST
    uint count, stride;
    PreviewAuthored.GetDimensions(count, stride);
    return count == shape.x * shape.y * shape.z && stride == 8u;
#else
    uint3 dims;
    PreviewAuthored.GetDimensions(dims.x, dims.y, dims.z);
    return all(dims == shape);
#endif
}

bool PreviewRaySegment(float3 origin, float3 direction, out float minT, out float maxT)
{
    minT = 0;
    maxT = PreviewForwardDepth.w;
    const float3 lo = PreviewBoundsMin.xyz;
    const float3 hi = PreviewBoundsMax.xyz;
    if (!UnifiedOpticalFinite(origin) || any(abs(origin) > PreviewMetreLimit) ||
        !UnifiedOpticalFinite(direction) || !UnifiedOpticalFinite(lo) || !UnifiedOpticalFinite(hi) ||
        any(abs(lo) > PreviewMetreLimit) || any(abs(hi) > PreviewMetreLimit) || any(hi - lo < 1e-5f))
        return false;
    [unroll] for (uint axis = 0; axis < 3u; ++axis)
    {
        const float d = direction[axis];
        const float o = origin[axis];
        if (d == 0)
        {
            if (o <= lo[axis] || o >= hi[axis])
                return false; // outside or along the strictly-vacuum face
        }
        else
        {
            const float a = (lo[axis] - o) / d;
            const float b = (hi[axis] - o) / d;
            minT = max(minT, min(a, b));
            maxT = min(maxT, max(a, b));
        }
    }
    return maxT > minT;
}

[numthreads(64, 1, 1)]
void Preview(uint3 dispatch : SV_DispatchThreadID)
{
    const uint2 extent = PreviewExtentSteps.xy;
    if (any(extent == 0) || any(extent > PreviewPixelLimit) || dispatch.x >= extent.x * extent.y)
        return;
    const uint2 pixel = uint2(dispatch.x % extent.x, dispatch.x / extent.x);
    const uint3 shape = PreviewShapeEnabled.xyz;
    const uint steps = PreviewExtentSteps.z;
    [branch] if (PreviewShapeEnabled.w != 1u || steps < 1u || steps > PreviewSampleLimit ||
        !(PreviewForwardDepth.w > 0 && PreviewForwardDepth.w <= PreviewMetreLimit) ||
        !(PreviewEyePerspective.w >= 0 && PreviewEyePerspective.w <= PreviewMetreLimit) ||
        !(PreviewRightHalfWidth.w > 0 && PreviewRightHalfWidth.w <= PreviewMetreLimit) ||
        !(PreviewUpHalfHeight.w > 0 && PreviewUpHalfHeight.w <= PreviewMetreLimit))
    {
        PreviewStore(pixel, dispatch.x, PreviewVacuum);
        return;
    }
    if (!PreviewShapeValid(shape))
    {
        PreviewStore(pixel, dispatch.x, PreviewVacuum);
        return;
    }

    const float2 centre = (float2(pixel) + 0.5f) / float2(extent);
    const float2 uv = centre * float2(2, -2) + float2(-1, 1);
    const float3 offset = uv.x * PreviewRightHalfWidth.w * PreviewRightHalfWidth.xyz +
                          uv.y * PreviewUpHalfHeight.w * PreviewUpHalfHeight.xyz;
    float3 origin = PreviewEyePerspective.xyz;
    float3 direction = PreviewForwardDepth.xyz;
    if (PreviewEyePerspective.w > 0)
        direction += offset * PreviewEyePerspective.w;
    else
        origin += offset;
    float n, f;
    const float length2 = dot(direction, direction);
    if (!(length2 > 1e-12f) || !UnifiedFieldVolumeFinite(length2) ||
        !PreviewRaySegment(origin, direction * rsqrt(length2), n, f))
    {
        PreviewStore(pixel, dispatch.x, PreviewVacuum);
        return;
    }

    direction *= rsqrt(length2);
    UnifiedOpticalFroxelState accum = UnifiedOpticalFroxelBegin();
    const float ds = (f - n) / steps;
    [loop] for (uint step = 0; step < steps; ++step)
    {
        const float3 localMetres = origin + direction * (n + (step + 0.5f) * ds);
#ifdef UNIFIED_OPTICAL_PREVIEW_PACKED_TEST
        const float4 authored = UnifiedOpticalSamplePacked(PreviewAuthored, localMetres,
            PreviewBoundsMin.xyz, PreviewBoundsMax.xyz, shape);
#else
        const float4 authored = UnifiedOpticalSampleTexture(PreviewAuthored, PreviewLinearClamp, localMetres,
            PreviewBoundsMin.xyz, PreviewBoundsMax.xyz, shape);
#endif
        if (!UnifiedOpticalFroxelAppend(accum, 0, authored, ds, true))
        {
            PreviewStore(pixel, dispatch.x, PreviewVacuum);
            return;
        }
    }
    float4 output = UnifiedOpticalFroxelFinish(accum);
    output.rgb = min(output.rgb, 65504.0f); // Protect the preview's RGBA16F output, not integration intermediates.
    PreviewStore(pixel, dispatch.x, output);
}
