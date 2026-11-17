#ifndef MESHLET_BOUNDS_HLSLI
#define MESHLET_BOUNDS_HLSLI

static const uint MeshletTriangleCount = 64u;
static const uint MeshletElementCount = 3u * MeshletTriangleCount;
static const uint MeshletBoundsStride = 32u;
static const float MeshletBoundsLimit = 3.402823e+38f;

groupshared float3 MeshletMinimum[MeshletTriangleCount];
groupshared float3 MeshletMaximum[MeshletTriangleCount];

void ReduceMeshletBounds(uint threadIndex, float3 low, float3 high)
{
    MeshletMinimum[threadIndex] = low;
    MeshletMaximum[threadIndex] = high;
    GroupMemoryBarrierWithGroupSync();
    [unroll] for (uint stride = MeshletTriangleCount / 2u; stride > 0; stride >>= 1)
    {
        if (threadIndex < stride)
        {
            MeshletMinimum[threadIndex] = min(MeshletMinimum[threadIndex], MeshletMinimum[threadIndex + stride]);
            MeshletMaximum[threadIndex] = max(MeshletMaximum[threadIndex], MeshletMaximum[threadIndex + stride]);
        }
        GroupMemoryBarrierWithGroupSync();
    }
}

#endif
