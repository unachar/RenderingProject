#include "UnifiedFieldOpticalFroxel.hlsli"
#include "UnifiedFieldOpticalEmptyMask.hlsli"

// Test artifact only: no D3D authoring viewport ABI or PSO is changed.
cbuffer OpticalSparseProofParams : register(b0)
{
    float4 ProofEyePerspective, ProofRight, ProofUp, ProofDirection, ProofLower, ProofUpper;
    uint4 ProofShapeEnabled, ProofExtentSteps;
    uint4 ProofMask0, ProofMask1, ProofMask2, ProofMask3;
};

Texture3D<float4> ProofTexture : register(t0);
SamplerState ProofSampler : register(s0);
#ifdef UNIFIED_OPTICAL_SPARSE_VULKAN
[[vk::image_format("rgba16f")]]
#endif
RWTexture2D<float4> ProofResult : register(u0);

bool ProofClip(float3 origin, float3 ray, out float low, out float high)
{
    low=0;
    high=ProofDirection.w;
    [unroll] for (uint a=0;a<3u;++a)
    {
        if (ray[a]==0)
        {
            if (origin[a]<=ProofLower[a] || origin[a]>=ProofUpper[a])
                return false;
        }
        else
        {
            const float t0=(ProofLower[a]-origin[a])/ray[a];
            const float t1=(ProofUpper[a]-origin[a])/ray[a];
            low=max(low,min(t0,t1));
            high=min(high,max(t0,t1));
        }
    }
    return high>low;
}

[numthreads(64,1,1)]
void Preview(uint3 id:SV_DispatchThreadID)
{
    const uint2 dims=ProofExtentSteps.xy;
    if (any(dims==0) || id.x>=dims.x*dims.y)
        return;
    const uint2 pixel=uint2(id.x%dims.x,id.x/dims.x);
    const uint steps=ProofExtentSteps.z;
    const bool diagnostic=(ProofExtentSteps.w&2u)!=0;
    const float4 background=diagnostic?0.f:float4(0,0,0,1);
    const uint3 shape=ProofShapeEnabled.xyz;
    uint3 stored;
    ProofTexture.GetDimensions(stored.x,stored.y,stored.z);
    if (any(shape!=stored) || ProofShapeEnabled.w!=1u || !steps || steps>64u)
    {
        ProofResult[pixel]=background;
        return;
    }
    const float2 xy=(float2(pixel)+0.5f)/float2(dims)*float2(2,-2)+float2(-1,1);
    const float3 offset=xy.x*ProofRight.w*ProofRight.xyz+xy.y*ProofUp.w*ProofUp.xyz;
    const float3 origin=ProofEyePerspective.xyz+(ProofEyePerspective.w==0?offset:0.f);
    const float3 ray=normalize(ProofDirection.xyz+(ProofEyePerspective.w>0?offset*ProofEyePerspective.w:0.f));
    float low,high;
    if (!ProofClip(origin,ray,low,high))
    {
        ProofResult[pixel]=background;
        return;
    }
    const float ds=(high-low)/steps;
    const bool enabled=(ProofExtentSteps.w&1u)!=0;
    uint actualSamples=0;
    UnifiedOpticalFroxelState acc=UnifiedOpticalFroxelBegin();
    [loop] for (uint i=0;i<steps;++i)
    {
        const float3 p=origin+ray*(low+(i+0.5f)*ds);
        if (enabled)
        {
            float3 node,uv;
            if (UnifiedOpticalCoordinates(p,ProofLower.xyz,ProofUpper.xyz,shape,node,uv) &&
                UnifiedOpticalProvedVacuum(node,shape,true,ProofMask0,ProofMask1,ProofMask2,ProofMask3))
                continue;
        }
        ++actualSamples;
        const float4 m=UnifiedOpticalSampleTexture(ProofTexture,ProofSampler,p,ProofLower.xyz,ProofUpper.xyz,shape);
        if (!UnifiedOpticalFroxelAppend(acc,0,m,ds,true))
        {
            ProofResult[pixel]=background;
            return;
        }
    }
    float4 outVal=UnifiedOpticalFroxelFinish(acc);
    outVal.rgb=min(outVal.rgb,65504.f);
    ProofResult[pixel]=diagnostic?float4(actualSamples,steps-actualSamples,0,1):outVal;
}
