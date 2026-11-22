#include "GpuSceneCommon.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t0);
StructuredBuffer<GPUMeshData> Meshes : register(t1);
ByteAddressBuffer Materials : register(t2);
RWStructuredBuffer<uint> Visibility : register(u0);

cbuffer SceneCullConstants : register(b0)
{
    row_major float4x4 ViewProjection;
    uint InstanceCount;
    uint MeshCount;
    uint MaterialCount;
    uint EnableFrustum;
};
[numthreads(64, 1, 1)] void main(uint3 dispatch : SV_DispatchThreadID) {
    uint id = dispatch.x;
    if (id >= InstanceCount)
    {
        return;
    }
    GPUInstanceData instance = Instances[id];
    if (!(instance.Flags & 1u) || instance.MeshIndex >= MeshCount || instance.MaterialIndex >= MaterialCount)
    {
        Visibility[id] = 0;
        return;
    }
    // GPU 上でも共有参照とインスタンスのレイアウトを検証する。
    GPUMeshData mesh = Meshes[instance.MeshIndex];
    uint parameterCount = Materials.Load(instance.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 48u);
    if (!mesh.VertexCount || parameterCount > GPU_SCENE_MATERIAL_PARAMETER_VECTORS)
    {
        Visibility[id] = 0;
        return;
    }
    const float frustumGuard = 1.02f;
    const float4 clipCenter = mul(float4(instance.BoundsCenter.xyz, 1.0f), ViewProjection);
    const float4 clipAxisX = ViewProjection[0] * instance.BoundsExtents.x;
    const float4 clipAxisY = ViewProjection[1] * instance.BoundsExtents.y;
    const float4 clipAxisZ = ViewProjection[2] * instance.BoundsExtents.z;
    const float4 baseNeg = clipCenter - clipAxisX;
    const float4 basePos = clipCenter + clipAxisX;
    const float4 yNeg0 = baseNeg - clipAxisY;
    const float4 yPos0 = baseNeg + clipAxisY;
    const float4 yNeg1 = basePos - clipAxisY;
    const float4 yPos1 = basePos + clipAxisY;
    const float4 corners[8] = {
        yNeg0 - clipAxisZ, yNeg1 - clipAxisZ, yPos0 - clipAxisZ, yPos1 - clipAxisZ,
        yNeg0 + clipAxisZ, yNeg1 + clipAxisZ, yPos0 + clipAxisZ, yPos1 + clipAxisZ
    };

    uint outside = 63u;
    [unroll] for (uint corner = 0; corner < 8; ++corner)
    {
        const float4 position = corners[corner];
        const float guardW = position.w * frustumGuard;
        uint mask = 0u;
        if (position.x < -guardW)
        {
            mask |= 1u;
        }
        if (position.x > guardW)
        {
            mask |= 2u;
        }
        if (position.y < -guardW)
        {
            mask |= 4u;
        }
        if (position.y > guardW)
        {
            mask |= 8u;
        }
        if (position.z < 0.0f)
        {
            mask |= 16u;
        }
        if (position.z > position.w)
        {
            mask |= 32u;
        }
        outside &= mask;
    }
    Visibility[id] = !EnableFrustum || !(instance.Flags & 2u) || outside == 0 ? 1u : 0u;
}
