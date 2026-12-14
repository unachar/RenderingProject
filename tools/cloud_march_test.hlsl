// This cs_5_0 WARP probe never accesses materials. Omit the unrelated SM 5.1
// bindless noise cache; all cloud code and cloud resources are the real ones.
#define PROCEDURAL_TEXTURE_INCLUDED
namespace ProceduralTexture { struct Parameters { float4 Unused; }; }
#include "../shader/hlsl/CloudCommon.hlsli"

RWStructuredBuffer<float4> Samples : register(u0);

[numthreads(16, 1, 1)]
void main(uint lane : SV_GroupIndex)
{
    const bool distant = CloudLayer.x > 0;
    float3 origin = distant ? float3(0, 0, 0) : float3(0, 500, 0);
    float3 ray = distant ? float3(0, 1, 0) : float3(1, 0, 0);
    const float2 pixel = float2(lane + 0.5, 0.5);
    // A nonzero test width requests horizontal rays at distinct heights in the same column.
    const bool profile = CloudExtent.x > 0;
    if (profile)
    {
        origin.y = lerp(CloudLayer.x, CloudLayer.y, pixel.x / CloudExtent.x);
        ray = float3(1, 0, 0);
    }
    CloudOutput actual = MarchCloudRay(origin, ray, CloudTrace.x, 0, pixel, false);
    if (profile)
    {
        Samples[lane] = actual.Color;
        return;
    }

    // Independent pre-optimization octave sum for a uniform horizontal ray:
    // unit sun at zenith or virtual moon; no atmosphere, ambient or powder.
    bool night = SkySunDirection.y < 0;
    float3 direction = night ? VirtualMoonDirection() : float3(0, 1, 0);
    float incident = night ? VirtualMoonIrradiance().r : 1.0;
    float opticalDepth = CloudMarchOpticalDepth(origin, direction, 600) * CloudShape.w;
    float light = 0;
    float weight = 1;
    [unroll] for (uint i = 0; i < 3; ++i)
    {
        light += weight * exp(-opticalDepth) * CloudPhase(0, weight);
        weight *= 0.5;
        opticalDepth *= 0.4;
    }
    Samples[lane] = float4(actual.Depth.y, actual.Color.a, actual.Color.r, incident * light * (1 - actual.Color.a) / 1.75);
}
