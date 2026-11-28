#define NATIVE_GEOMETRY_DEBUG
// VirtualGeometryTraversalCS がアルファテスト・マスク・両面を既に除外済みのため、
// ピクセルシェーダーの discard/clip を外して保守的 Early-Z（SV_DepthLessEqual + GREATER）を有効化する。
#define SHADER_NATIVE_OPAQUE_NO_DISCARD
#define main ShadeNativeGeometry
#include "GPUDrivenOpaquePS.hlsl"
#undef main

GBufferDepthOutput ShadeNativeGeometryWithDebug(PSInput3D input, bool frontFace)
{
    GBufferDepthOutput output = ShadeNativeGeometry(input, frontFace);
    if (GeometryDebugView != 0)
    {
        // Native cluster captures read the emission target.
        output.EmissionAO = float4(input.Diffuse.rgb, 1);
    }
    return output;
}

#ifdef VIRTUAL_GEOMETRY_NO_DEPTH_EXPORT
// 深度を出力しない版（VirtualGeometryOpaqueNoDepthPS.hlsl）。POM（ピクセル深度オフセット）を使わないマテリアル専用。
// ピクセルシェーダーが深度を出力すると VRS の粗いシェーディングが無効になる（D3D12 の仕様）ため、
// POM の無いマテリアルはこちらで描き、接近時の 2×2 シェーディングを効かせる。
// POM が無ければ出力深度は補間深度と同じなので、見た目は深度を出力する版と変わらない。
GBufferOutput main(PSInput3D input, bool frontFace : SV_IsFrontFace)
{
    const GBufferDepthOutput shaded = ShadeNativeGeometryWithDebug(input, frontFace);
    GBufferOutput output;
    output.Color = shaded.Color;
    output.Normal = shaded.Normal;
    output.Depth = shaded.Depth;
    output.Material = shaded.Material;
    output.Shadow = shaded.Shadow;
    output.EmissionAO = shaded.EmissionAO;
    return output;
}
#else
GBufferDepthOutput main(PSInput3D input, bool frontFace : SV_IsFrontFace)
{
    return ShadeNativeGeometryWithDebug(input, frontFace);
}
#endif
