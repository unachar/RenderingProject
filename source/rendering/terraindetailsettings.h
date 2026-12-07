#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

// =====================================================================================================
// ディスプレイスメント地形 Plane のピクセル側の細部（超解像）の調整値。
// 実行時に UI（Mesh Shader ウィンドウ）で変更でき、GPU 駆動 / メッシュレット / Nanite の不透明ピクセルシェーダーへ
// ルート定数（b5 の TextureLimits の後ろ、4 番目から 9 個）で渡す。HLSL は DisplacementDetail.hlsli の
// DisplacementDetailParams と同じ並び。
//  ・超解像：解析微分つき fBm、浸食の溝、高さマップ自身の高周波タイリング、式のリアルタイム評価（常時有効）
//  ・キャビティ：谷を暗くする AO
//  ・セルフシャドウ：高さマップをたどる主光源の影
// 頂点は動かさないので、影 / DXR との形の食い違いは増えない。
// =====================================================================================================
struct TerrainDetailSettings
{
    static constexpr float kDefaultSuperResolutionDistance = 4.0f;

    bool SuperResolution = true;
    bool Cavity = true;
    bool SelfShadow = true;
    bool NeuralGradient = false;
    float FbmStrength = 0.4f;     // 等方な細かい起伏（勾配の大きさに対する比）
    float GullyStrength = 0.8f;   // 浸食の溝（急斜面ほど強い）
    float TiledStrength = 0.8f;   // 高さマップ自身の高周波タイリング
    float TiledScale = 9.37f;     // タイリングの倍率（非整数にして元の地形と周期を揃えない）
    float CavityStrength = 1.5f;  // 谷の AO の濃さ
    int ShadowSteps = 12;         // セルフシャドウの光方向のステップ数（1 ステップ = 2 テクセル）
    float ShadowStrength = 1.0f;  // セルフシャドウの濃さ
    // 超解像が効き始める距離の倍率（表示解像度基準）。1 = ピクセルが細部の波長を解像できる距離（ナイキスト）。
    // 4 付近にすると、ベイク解像度の粗さが目立ち始める中近景から自然に超解像へ移行する。
    float SuperResolutionDistance = kDefaultSuperResolutionDistance;

    static constexpr uint32_t kConstantCount = 9;

    // HLSL の DisplacementDetailParams の並び：flags, fbm, gully, tiled, tiledScale, cavity, shadowSteps, shadowStrength,
    // distanceScale
    void Pack(uint32_t (&out)[kConstantCount], float resolutionScale = 1.0f) const
    {
        const auto bits = [](float value)
        {
            uint32_t result = 0;
            std::memcpy(&result, &value, sizeof(result));
            return result;
        };

        // ピクセル超解像（ビット 0）は常に有効とする。
        uint32_t flags = 1u;
        if (Cavity)
        {
            flags |= 2u;
        }
        if (SelfShadow)
        {
            flags |= 4u;
        }
        if (NeuralGradient)
        {
            flags |= 8u;
        }

        // 上位 16 ビットへ内部解像度スケールを格納する。
        // シェーダー側で「表示解像度基準のテクセル拡大率（Catmull-Rom・リアルタイム式評価）」と
        // 「合成超解像の開始距離倍率（SuperResolutionDistance）」を分離して判定できるようにする。
        const float clampedResolutionScale = std::clamp(resolutionScale, 0.25f, 1.0f);
        const float clampedDistanceScale = std::clamp(SuperResolutionDistance, 1.0f, 64.0f);
        const uint32_t packedResolutionScale =
            static_cast<uint32_t>(std::lround(clampedResolutionScale * 65535.0f));
        flags |= (packedResolutionScale & 0xffffu) << 16u;

        out[0] = flags;
        out[1] = bits(std::max(FbmStrength, 0.0f));
        out[2] = bits(std::max(GullyStrength, 0.0f));
        out[3] = bits(std::max(TiledStrength, 0.0f));
        out[4] = bits(std::clamp(TiledScale, 1.5f, 64.0f));
        out[5] = bits(std::max(CavityStrength, 0.0f));
        out[6] = static_cast<uint32_t>(std::clamp(ShadowSteps, 1, 32));
        out[7] = bits(std::clamp(ShadowStrength, 0.0f, 1.0f));
        out[8] = bits(clampedDistanceScale);
    }

    static TerrainDetailSettings& Get()
    {
        static TerrainDetailSettings settings;
        return settings;
    }
};
