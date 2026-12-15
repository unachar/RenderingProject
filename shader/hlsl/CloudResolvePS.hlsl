#include "CloudCommon.hlsli"

// 雲の時間方向の蓄積。CloudRaymarchPS はフレームごとにピクセル内の位置とステップの開始位置をずらすので、
// 前フレームの結果へ再投影して混ぜると、縞・段差・遠景のエイリアスが平均されて消える。
// 入力：t33 = このフレームのレイマーチ（散乱・透過率）、t34 = 距離、t36 = 前フレームの蓄積結果。
Texture2D<float4> CloudHistory : register(t36);
SamplerState CloudClamp : register(s4);

// 画面外や背面など、履歴を使えない画素では近傍の 8 点が必要ない。
bool TryCloudHistoryUv(float2 uv, int2 pixel, out float2 previousUv)
{
    previousUv = 0;
    if (CloudQuality.z != 0 || CloudTemporal.y <= 0)
    {
        return false;
    }

    const float2 depths = CloudDepth.Load(int3(pixel, 0));
    const float3 origin = CameraRayOrigin(uv, PPCameraPos.xyz, PPInvViewProjection);
    // 前景までの距離が雲層との高低差より短ければ、どの方向にも雲はない。
    // 輪郭をまたぐ 3×3 の分散クリップだけでは、以前の雲が手前の物体に残る。
    // 空の抜けや、ジッターで視線の始点が動く正投影では従来どおり蓄積する。
    [branch] if (depths.x < CloudTrace.x && depths.y == CloudTrace.x &&
                 !(CloudTemporal.z > 0.5 && CameraProjectionIsOrthographic(PPInvViewProjection)))
    {
        const float2 bounds = CloudHeightBounds();
        if (depths.x < max(bounds.x - origin.y, origin.y - bounds.y))
        {
            return false;
        }
    }

    // 雲の代表距離（不透明度で重み付けした距離）の点を、前フレームの画面へ投影する。
    const float3 position = origin + ReconstructPostProcessViewRayCommon(uv) * depths.y;
    const float4 previousClip = mul(float4(position, 1), CloudPreviousViewProjection);
    if (previousClip.w <= 0.000001)
    {
        return false;
    }
    previousUv = previousClip.xy / previousClip.w * float2(0.5, -0.5) + 0.5;
    return !(any(previousUv < 0) || any(previousUv > 1));
}

float4 main(PSInputPostProcess input) : SV_Target0
{
    const int2 pixel = int2(input.Position.xy);
    float2 previousUv;
    if (!TryCloudHistoryUv(input.TexCoord, pixel, previousUv))
    {
        return CloudScatteringTransmittance.Load(int3(pixel, 0));
    }

    // 3×3 近傍の平均と標準偏差で履歴を抑える範囲を決める（分散クリッピング、Salvi 2016）。
    // 雲の移動・視差・遮蔽の変化で古くなった履歴を、今のフレームにあり得る値へ寄せて残像を防ぐ。
    const int2 lastPixel = int2(CloudExtent.zw) - 1;
    float4 current = 0;
    float4 mean = 0;
    float4 meanSquare = 0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            float4 neighbor = CloudScatteringTransmittance.Load(int3(clamp(pixel + int2(x, y), 0, lastPixel), 0));
            // 集計順を変えず、中央の値を最後の補間にも使う。
            if (x == 0 && y == 0)
            {
                current = neighbor;
            }
            mean += neighbor;
            meanSquare += neighbor * neighbor;
        }
    }
    mean /= 9;
    meanSquare /= 9;
    const float4 deviation = sqrt(max(meanSquare - mean * mean, 0));
    const float clipScale = 1.25;
    const float4 low = mean - deviation * clipScale;
    const float4 high = mean + deviation * clipScale;

    float4 history = CloudHistory.SampleLevel(CloudClamp, previousUv, 0);
    history = clamp(history, low, high);
    float4 resolved = lerp(current, history, CloudTemporal.y);
    // 前フレームの晴れ間が遮光済みの太陽円盤・フレアを再び照らさないようにする。
    resolved.a = lerp(current.a, resolved.a, smoothstep(0.001, 0.025, current.a));
    return resolved;
}
