#include "UnifiedFieldOpticalFroxel.hlsli"
#include "UnifiedFieldOpticalEmptyMask.hlsli"

#ifdef UNIFIED_OPTICAL_PREVIEW_PACKED_TEST
#error SparseV1 is the native Texture3D preview path, not the packed software fixture.
#endif

// SparseV1 ABI: production b0 is unchanged (128 B); b1 is five uint4s
// (80 B). b0's existing extent pad and b1's header must both carry this
// exact tag. A stale/missing/unknown header always uses the dense sampler.
// The producer must attach b1 only to the exact sealed resident texture.
static const uint UnifiedOpticalSparseV1Tag = 0x53505631u;

#ifdef UNIFIED_OPTICAL_PREVIEW_VULKAN_IMAGE_TEST
[[vk::binding(3, 0)]]
#endif
cbuffer UnifiedOpticalSparseV1Proof : register(b1)
{
    uint4 SparseV1ShapeTag;
    uint4 SparseV1Mask0, SparseV1Mask1, SparseV1Mask2, SparseV1Mask3;
};

float4 UnifiedOpticalSparseV1Sample(Texture3D<float4> field, SamplerState linearClamp, float3 localMetres,
                                    float3 lowerMetres, float3 upperMetres, uint3 shape);

// Use the exact production projection, ray clipping, steps, ordered optical
// integration and output limits. Only the LOD0 Texture3D call is substituted.
#define Preview SparseV1
#define UnifiedOpticalSampleTexture UnifiedOpticalSparseV1Sample
#include "UnifiedFieldOpticalFroxelPreviewCS.hlsl"
#undef UnifiedOpticalSampleTexture
#undef Preview

float4 UnifiedOpticalSparseV1Sample(Texture3D<float4> field, SamplerState linearClamp, float3 localMetres,
                                    float3 lowerMetres, float3 upperMetres, uint3 shape)
{
    [branch] if (PreviewExtentSteps.w != UnifiedOpticalSparseV1Tag ||
        any(SparseV1ShapeTag != uint4(32u,32u,32u,UnifiedOpticalSparseV1Tag)) ||
        any(shape != SparseV1ShapeTag.xyz) ||
        !any(SparseV1Mask0 | SparseV1Mask1 | SparseV1Mask2 | SparseV1Mask3))
        return UnifiedOpticalSampleTexture(field,linearClamp,localMetres,lowerMetres,upperMetres,shape);

    float3 node, uv;
    if (!UnifiedOpticalCoordinates(localMetres,lowerMetres,upperMetres,shape,node,uv) ||
        any(localMetres <= lowerMetres) || any(localMetres >= upperMetres))
        return 0;
    uint3 stored;
    field.GetDimensions(stored.x,stored.y,stored.z);
    if (any(stored != shape))
        return UnifiedOpticalSampleTexture(field,linearClamp,localMetres,lowerMetres,upperMetres,shape);

    [branch] if (UnifiedOpticalProvedVacuum(node,shape,true,SparseV1Mask0,SparseV1Mask1,SparseV1Mask2,SparseV1Mask3))
        return 0;
    // Reuse the exact coordinate used for the certificate. No new jitter,
    // sample schedule, layer composition or opacity termination.
    return field.SampleLevel(linearClamp,uv,0);
}
