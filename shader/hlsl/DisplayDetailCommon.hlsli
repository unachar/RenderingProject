#ifndef DISPLAY_DETAIL_COMMON_HLSLI
#define DISPLAY_DETAIL_COMMON_HLSLI
#include "TemporalMaterialState.hlsli"
// 表示解像度のマテリアル再評価（GPUDrivenDisplayDetailCS / GPUDrivenDisplayDetailMask）の共通部分。
// 定数は common.hlsl の SHADER_DISPLAY_MATERIAL_DETAIL（DisplayDetailParams / DisplayDetailIndices）。

// TemporalUpscaleCS.hlsl の kAnimationStateBase / kAnimationStateRange と同じ符号化
static const uint kTsrAnimationStateBase = 160u;
static const float kTsrAnimationStateRange = 95.0f;
// これ未満のアニメーションの記憶では、TSR の履歴が細部を保っているので何もしない
static const float kMinimumAnimation = 0.05f;
// アニメーションの記憶から置き換えの重みへの倍率（記憶は毎フレーム 0.9 倍で減るので、強い所は全量で置き換える）
static const float kAnimationWeightGain = 2.0f;
static const uint kAnimatedGraphInUseBit = 0x80000000u;

bool DisplayDetailHasAnimatedGraph()
{
    return (DisplayDetailIndices.x & kAnimatedGraphInUseBit) != 0u;
}

uint DisplayDetailInputIndex()
{
    return DisplayDetailIndices.x & ~kAnimatedGraphInUseBit;
}

float DecodeTsrAnimation(float alpha)
{
    const uint state = (uint)round(saturate(alpha) * 255.0f);
    return state >= kTsrAnimationStateBase ? float(state - kTsrAnimationStateBase) / kTsrAnimationStateRange : 0.0f;
}

// TSR 履歴のアルファから、この表示画素の TSR 出力を置き換える重み（0 なら何もしない画素）
float DisplayDetailWeight(float historyAlpha)
{
    const float animation = DecodeTsrAnimation(historyAlpha);
    return animation >= kMinimumAnimation ? saturate(animation * kAnimationWeightGain) * DisplayDetailParams.z : 0.0f;
}

// TSR の細部履歴は輝度変化の方向と不安定度を y に保存する。|y| > 1 は細いジオメトリの印。
float DisplayDetailInstability(uint2 pixel)
{
    // CPU 側では細部履歴の SRV を TSR 入力の直後へ配置する。
    const Texture2D<float2> history = ResourceDescriptorHeap[DisplayDetailInputIndex() + 1u];
    const float instability = abs(history.Load(int3(pixel, 0)).y);
    return instability <= 1.0f ? smoothstep(0.25f, 0.7f, instability) : 0.0f;
}

// 表示画素の中心（ジッターなしの正規化 UV）に対応する内部解像度の画素位置。
// 内部解像度の画素 i のサンプルは、ジッター付き UV の (i + 0.5) / 内部解像度 にある。
float2 InternalPositionForDisplayUv(float2 uv, uint2 internalExtent)
{
    return (uv + DisplayDetailParams.xy) * float2(internalExtent) - 0.5f;
}

// 露出込みの Reinhard。TSR 出力の表示変換（トーンマップ）の局所的な傾きの近似に使う。
float3 DisplayApprox(float3 linearColor, float exposure)
{
    const float3 exposed = max(linearColor, 0.0f) * exposure;
    return exposed / (1.0f + exposed);
}

float DisplayDetailExposure()
{
    return DisplayDetailParams.w > 0.001f ? DisplayDetailParams.w : 1.0f;
}
#endif
