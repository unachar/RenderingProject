#define NATIVE_GEOMETRY_DEBUG
// VirtualGeometryTraversalCS がアルファテスト・マスク・両面を既に除外済みのため、
// ピクセルシェーダーの discard/clip を外して保守的 Early-Z（SV_DepthLessEqual + GREATER）を有効化する。
#define SHADER_NATIVE_OPAQUE_NO_DISCARD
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
