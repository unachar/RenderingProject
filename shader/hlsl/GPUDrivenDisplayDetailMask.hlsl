// =====================================================================================================
// 表示解像度のマテリアル再評価・ラスター版の深度マスク（GPUDrivenRenderer::ResolveDisplayMaterialDetail）
//
//   ラスター G-buffer のフレームは Visibility バッファが無いので、表示解像度で三角形 ID を描き直す。
//   描く前にこの全画面パスで表示解像度の深度を埋める（逆 Z、比較は GREATER）。
//     内部解像度の深度（周りの 2x2 で一番奥）を少し奥へずらした値。内部解像度で手前にあった物体に
//     隠れる三角形は深度テストで落ち、ピクセルシェーダーが走らない。見えている面だけが残る。
//
//   TSR が明滅またはアニメーションを検出した画素に ID の描き直しを絞る。
// =====================================================================================================
#define SHADER_3D
#define SHADER_GPU_DRIVEN
#define SHADER_DISPLAY_MATERIAL_DETAIL
#include "common.hlsl"
#include "DisplayDetailCommon.hlsli"

RWTexture2D<float4> TsrHistory : register(u3);   // 表示解像度、アルファに TSR の履歴状態
RWTexture2D<float> InternalDepth : register(u4); // 内部解像度の G-buffer 深度（逆 Z）

// 内部解像度の深度を奥へずらす割合（逆 Z の深度はほぼ 1 / 視点距離なので、距離の約 2% に当たる）
static const float kDepthSlack = 0.02f;
// 逆 Z の一番手前。GREATER の深度テストをどの三角形も通らない
static const float kRejectAllDepth = 1.0f;

float4 FullscreenVS(uint vertex : SV_VertexID) : SV_Position
{
    const float2 corner = float2((vertex << 1) & 2u, vertex & 2u);
    return float4(corner * float2(2.0f, -2.0f) + float2(-1.0f, 1.0f), 0.0f, 1.0f);
}

float MaskPS(float4 position : SV_Position) : SV_Depth
{
    uint2 displayExtent, internalExtent;
    TsrHistory.GetDimensions(displayExtent.x, displayExtent.y);
    InternalDepth.GetDimensions(internalExtent.x, internalExtent.y);
    const uint2 pixel = uint2(position.xy);
    const float historyAlpha = TsrHistory[pixel].a;
    const bool animated = IsCurrentFrameMaterial(historyAlpha) ||
                          (DisplayDetailHasAnimatedGraph() && DisplayDetailWeight(historyAlpha) > 0.0f);
    if (!animated && DisplayDetailInstability(pixel) == 0.0f)
    {
        return kRejectAllDepth;
    }
    const float2 uv = (float2(pixel) + 0.5f) / float2(displayExtent);
    const int2 internalBase = (int2)floor(InternalPositionForDisplayUv(uv, internalExtent));
    const int2 lastInternal = int2(internalExtent) - 1;
    float farthest = kRejectAllDepth;
    [unroll] for (uint i = 0; i < 4u; ++i)
    {
        const int2 samplePixel = clamp(internalBase + int2(i & 1u, i >> 1u), 0, lastInternal);
        farthest = min(farthest, InternalDepth[samplePixel]);
    }
    return farthest * (1.0f - kDepthSlack);
}
