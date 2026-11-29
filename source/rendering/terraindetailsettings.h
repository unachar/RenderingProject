#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>

// =====================================================================================================
// チャンク Plane（ディスプレイスメント地形）のピクセル側の細部（超解像）の調整値。
// 実行時に UI（Mesh Shader ウィンドウ）で変更でき、GPU 駆動 / メッシュレット / Nanite の不透明ピクセルシェーダーへ
// ルート定数（b5 の TextureLimits の後ろ、4 番目から 8 個）で渡す。HLSL は DisplacementDetail.hlsli の
// DisplacementDetailParams と同じ並び。
//  ・超解像：解析微分つき fBm、浸食の溝、高さマップ自身の高周波タイリング（勾配に足す）
//  ・キャビティ：谷を暗くする AO
//  ・セルフシャドウ：高さマップをたどる主光源の影
// 頂点は動かさないので、影 / DXR との形の食い違いは増えない。
// =====================================================================================================
struct TerrainDetailSettings
{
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
    // 超解像が効き始める距離の倍率。1 = ピクセルが細部の波長を解像できる距離（物理的に正しい上限）。
    // 大きくするほど遠くから細部が出るが、1 を超えた分は解像できない細部なので遠景でちらつくことがある
    float SuperResolutionDistance = 1.0f;

    static constexpr uint32_t kConstantCount = 9;

    // HLSL の DisplacementDetailParams の並び：flags, fbm, gully, tiled, tiledScale, cavity, shadowSteps, shadowStrength,
    // distanceScale
    void Pack(uint32_t (&out)[kConstantCount]) const
    {
        const auto bits = [](float value) {
            uint32_t result = 0;
            std::memcpy(&result, &value, sizeof(result));
            return result;
        };
        out[0] = (SuperResolution ? 1u : 0u) | (Cavity ? 2u : 0u) | (SelfShadow ? 4u : 0u) |
                 (NeuralGradient ? 8u : 0u);
        out[1] = bits(std::max(FbmStrength, 0.0f));
        out[2] = bits(std::max(GullyStrength, 0.0f));
        out[3] = bits(std::max(TiledStrength, 0.0f));
        out[4] = bits(std::clamp(TiledScale, 1.5f, 64.0f));
        out[5] = bits(std::max(CavityStrength, 0.0f));
        out[6] = static_cast<uint32_t>(std::clamp(ShadowSteps, 1, 32));
        out[7] = bits(std::clamp(ShadowStrength, 0.0f, 1.0f));
        out[8] = bits(std::clamp(SuperResolutionDistance, 1.0f, 64.0f));
    }

    static TerrainDetailSettings& Get()
    {
        static TerrainDetailSettings settings;
        return settings;
    }
};
