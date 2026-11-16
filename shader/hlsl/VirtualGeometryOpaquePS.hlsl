#define NATIVE_GEOMETRY_DEBUG
#define main ShadeNativeGeometry
#include "GPUDrivenOpaquePS.hlsl"
#undef main

GBufferDepthOutput main(PSInput3D input, bool frontFace : SV_IsFrontFace)
{
    GBufferDepthOutput output = ShadeNativeGeometry(input, frontFace);
    if (GeometryDebugView != 0)
    {
        // Native cluster captures read the emission target.
        output.EmissionAO = float4(input.Diffuse.rgb, 1);
    }
    return output;
}
