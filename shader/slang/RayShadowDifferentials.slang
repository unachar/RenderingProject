// These helpers are lowered to HLSL for the engine's DXC and NRD pipelines.
[ForwardDifferentiable]
float4 OffsetHomogeneousDepth(no_diff float4 world, no_diff float4 depthRow, float depthOffset)
{
    return world + depthOffset * depthRow;
}

float3 RayDepthDirection(float4 farPoint, float4 depthRow)
{
    let line = fwd_diff(OffsetHomogeneousDepth)(farPoint, depthRow, diffPair(0.0f, 1.0f));
    // Keep the homogeneous numerator to avoid a divide by W on infinite projections.
    return normalize(line.d.xyz * line.p.w - line.p.xyz * line.d.w);
}

[BackwardDifferentiable]
float PlaneXY(no_diff float4 frustum, no_diff float2 normalXY, float3 uvWithConstant)
{
    return dot(normalXY, uvWithConstant.xy * frustum.zw + uvWithConstant.z * frustum.xy);
}

float3 SigmaPlaneCoefficients(float4 frustum, float2 normalXY)
{
    var uvWithConstant = diffPair(float3(0.0f, 0.0f, 0.0f));
    bwd_diff(PlaneXY)(frustum, normalXY, uvWithConstant, 1.0f);
    return uvWithConstant.d;
}

StructuredBuffer<float4> RayShadowDifferentialsInput;
RWStructuredBuffer<float3> RayShadowDifferentialsOutput;

[shader("compute")]
[numthreads(1, 1, 1)]
void RayShadowDifferentialsExport(uint3 thread : SV_DispatchThreadID)
{
    let first = RayShadowDifferentialsInput[thread.x * 2];
    let second = RayShadowDifferentialsInput[thread.x * 2 + 1];
    RayShadowDifferentialsOutput[thread.x * 2] = RayDepthDirection(first, second);
    RayShadowDifferentialsOutput[thread.x * 2 + 1] = SigmaPlaneCoefficients(first, second.xy);
}
