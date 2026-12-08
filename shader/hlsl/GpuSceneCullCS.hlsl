#include "GpuSceneCommon.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t0);
StructuredBuffer<GPUMeshData> Meshes : register(t1);
ByteAddressBuffer Materials : register(t2);
RWStructuredBuffer<uint> Visibility : register(u0);

cbuffer SceneCullConstants : register(b0)
{
    float4 FrustumPlanes[6];
    uint InstanceCount;
    uint MeshCount;
    uint MaterialCount;
    uint EnableFrustum;
};

[numthreads(64, 1, 1)]
void main(uint3 dispatch : SV_DispatchThreadID)
{
    const uint id = dispatch.x;
    if (id >= InstanceCount)
    {
        return;
    }

    const uint flags = Instances[id].Flags;
    const uint meshIndex = Instances[id].MeshIndex;
    const uint materialIndex = Instances[id].MaterialIndex;
    if ((flags & 1u) == 0u || meshIndex >= MeshCount || materialIndex >= MaterialCount)
    {
        Visibility[id] = 0u;
        return;
    }

    // GPU 上でも共有参照とインスタンスのレイアウトを検証する。
    const uint vertexCount = Meshes[meshIndex].VertexCount;
    const uint parameterCount = Materials.Load(materialIndex * GPU_SCENE_MATERIAL_STRIDE + 48u);
    if (vertexCount == 0u || parameterCount > GPU_SCENE_MATERIAL_PARAMETER_VECTORS)
    {
        Visibility[id] = 0u;
        return;
    }

    if (EnableFrustum == 0u || (flags & 2u) == 0u)
    {
        Visibility[id] = 1u;
        return;
    }

    const float3 boundsCenter = Instances[id].BoundsCenter.xyz;
    const float3 boundsExtents = Instances[id].BoundsExtents.xyz;

    // 6-plane AABB test is mathematically equivalent to the 8-corner clip-space test
    // while terminating on the first separating plane.
    [unroll] for (uint planeIndex = 0u; planeIndex < 6u; ++planeIndex)
    {
        const float4 plane = FrustumPlanes[planeIndex];
        const float distance = dot(plane.xyz, boundsCenter) + plane.w;
        const float projected = dot(abs(plane.xyz), boundsExtents);
        if (distance < -projected)
        {
            Visibility[id] = 0u;
            return;
        }
    }

    Visibility[id] = 1u;
}
