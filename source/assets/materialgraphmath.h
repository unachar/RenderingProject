#pragma once
// ============================================================================
// マテリアルグラフの演算定義（HLSL 生成と CPU プレビューで共有する）
//  ・単項 / 二項演算の CPU 実装と HLSL 関数名
//  ・入力ピンが未接続のときの特別な既定値（UV / Time / World Position）
//  ・Noise / Rotator / Sphere Mask の HLSL ヘルパー
// ============================================================================
#include "materialgraph.h"
#include <algorithm>
#include <cmath>
#include <string>

namespace MaterialGraphMath
{
    using Kind = MaterialNodeKind;
    using uint = unsigned int;
    using std::abs;
    using std::clamp;
    using std::floor;
    using std::max;
    using std::min;
    using std::sqrt;

    // Rec. 709 / linear sRGB の RGB から相対輝度を求める係数。
    inline constexpr std::array<float, 4> LuminanceWeights = {0.2126f, 0.7152f, 0.0722f, 0.0f};

#include "../../shader/hlsl/MaterialGraphTerrain.hlsli"

    inline bool IsUnary(Kind kind)
    {
        return (kind >= Kind::Abs && kind <= Kind::DDY) || kind == Kind::Logarithm10 || kind == Kind::Exponential2;
    }

    inline bool IsBinary(Kind kind)
    {
        return kind >= Kind::Power && kind <= Kind::Arctangent2;
    }

    inline bool IsConstantNode(Kind kind)
    {
        return kind == Kind::Constant || kind == Kind::ScalarParameter || kind == Kind::VectorParameter ||
               kind == Kind::ColorParameter || kind == Kind::Constant2Vector || kind == Kind::Constant3Vector ||
               kind == Kind::Constant4Vector || kind == Kind::Vector2Parameter;
    }

    enum class SpecialInput
    {
        None,
        UV,
        Time,
        WorldPosition
    };

    // これらの Position 入力は WorldPosition ではなく、グラフの SolidSpace 設定に従う。
    inline bool UsesSolidPosition(Kind kind)
    {
        return kind == Kind::Noise || kind == Kind::SolidTexture || kind == Kind::SolidPattern ||
               kind == Kind::SolidCoordinate || kind == Kind::ConvertToSolid || kind == Kind::TriplanarTexture;
    }

    // 未接続の入力が「定数」ではなく、ピクセル / 時間の値を使うピン（UE と同じ挙動）
    inline SpecialInput DefaultInput(Kind kind, size_t input)
    {
        if ((kind == Kind::RenderFlowUV || kind == Kind::FlowMap || kind == Kind::FlipbookUV ||
             kind == Kind::ParallaxOcclusionMapping) && input == 0)
        {
            return SpecialInput::UV;
        }
        if (((kind == Kind::RenderFlowUV || kind == Kind::FlowMap) && input == 2) ||
            (kind == Kind::RenderRadialPulse && input == 1))
        {
            return SpecialInput::Time;
        }
        if ((kind == Kind::LoopPhase || kind == Kind::SinePulse || kind == Kind::SteppedTime) && input == 0)
        {
            return SpecialInput::Time;
        }
        if (kind == Kind::RenderRadialPulse && input == 0)
        {
            return SpecialInput::WorldPosition;
        }
        if ((kind == Kind::TextureSample || kind == Kind::Panner || kind == Kind::Rotator ||
             kind == Kind::TilingAndOffset || kind == Kind::SceneTexture) && input == 0)
        {
            return SpecialInput::UV;
        }
        if ((kind == Kind::Panner || kind == Kind::Rotator) && input == 1)
        {
            return SpecialInput::Time;
        }
        if ((kind == Kind::Noise || kind == Kind::CaveTunnel || kind == Kind::CaveChamber ||
             kind == Kind::CaveRockDetail || kind == Kind::ProceduralRockStrata || kind == Kind::WorldHeight ||
             kind == Kind::HeightColorRamp || kind == Kind::HeightBandMask || kind == Kind::WorldBoxMask ||
             kind == Kind::WorldChecker) && input == 0)
        {
            return SpecialInput::WorldPosition;
        }
        if ((kind == Kind::LinearGradient || kind == Kind::RadialGradient || kind == Kind::Voronoi ||
             kind == Kind::ProceduralNoise || kind == Kind::FractalNoise || kind == Kind::TerrainErosion ||
             kind == Kind::MoteTerrain || kind == Kind::MoteStone ||
             kind == Kind::TerrainTemperature || kind == Kind::TerrainMoisture || kind == Kind::ProceduralUVWarp ||
             kind == Kind::ProceduralCellEdges || IsConvertTextureNode(kind)) &&
            input == 0)
        {
            return SpecialInput::UV;
        }
        // 立体テクスチャの Position（未接続 = 位置を 0〜1 にしたもの。ノード側で * 0.5 + 0.5 する）
        if ((kind == Kind::SolidTexture || kind == Kind::SolidPattern || kind == Kind::SolidCoordinate) && input == 0)
        {
            return SpecialInput::WorldPosition;
        }
        if (kind == Kind::ConvertToSolid && input == 0)
        {
            return SpecialInput::UV; // 未変換：UV で評価した入力（= テクスチャに作る 2D の値）
        }
        if (kind == Kind::ConvertToSolid && input == 1)
        {
            return SpecialInput::WorldPosition;
        }
        if (kind == Kind::TriplanarTexture && input == 0)
        {
            return SpecialInput::WorldPosition;
        }
        if (kind == Kind::ConvertToTexture && input == 1)
        {
            return SpecialInput::UV;
        }
        if (kind == Kind::BumpOffset && input == 3)
        {
            return SpecialInput::UV;
        }
        if (kind == Kind::RotateAboutAxis && input == 3)
        {
            return SpecialInput::WorldPosition;
        }
        return SpecialInput::None;
    }

    // ---- プロシージャルスタジオのノイズ（名前は ProcStudio::Basis / FractalType の並び）
    inline constexpr int kNoiseBasisCount = 22;
    inline constexpr int kNoiseFractalCount = 9;

    inline const char* NoiseBasisName(int index)
    {
        static const char* names[kNoiseBasisCount] = {"Perlin",
                                                      "Value",
                                                      "Worley",
                                                      "Cell Edge",
                                                      "White",
                                                      "Simplex",
                                                      "Voronoi",
                                                      "Cell",
                                                      "Gabor",
                                                      "Wavelet",
                                                      "Curl",
                                                      "Value Gradient",
                                                      "Sparse Convolution",
                                                      "Spot",
                                                      "Local Random",
                                                      "Chevron",
                                                      "Lattice Free",
                                                      "Phasor",
                                                      "Anisotropic Gabor",
                                                      "Harmonic",
                                                      "Flow",
                                                      "Ridged"};
        return names[std::clamp(index, 0, kNoiseBasisCount - 1)];
    }

    inline const char* NoiseFractalName(int index)
    {
        static const char* names[kNoiseFractalCount] = {"fBm",
                                                        "Ridged",
                                                        "Billow",
                                                        "Turbulence",
                                                        "Hybrid Multifractal",
                                                        "Domain Warp",
                                                        "None",
                                                        "Multifractal",
                                                        "Heterogeneous Multifractal"};
        return names[std::clamp(index, 0, kNoiseFractalCount - 1)];
    }

    inline const char* NoiseCombineModeName(int index)
    {
        static const char* names[] = {"Mix",     "Add", "Subtract", "Multiply",   "Screen",
                                      "Overlay", "Min", "Max",      "Difference", "Height Blend"};
        static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(MaterialNoiseCombineMode::Count));
        return names[std::clamp(index, 0, static_cast<int>(MaterialNoiseCombineMode::Count) - 1)];
    }

    // Noise Combine（HLSL 側の MG_NoiseCombine と同じ計算）
    //  Mix 以外は「A に B を合成した結果」へ Factor（不透明度）で寄せる。Height Blend は Factor = 境界の幅
    inline float NoiseCombine(int mode, float a, float b, float factor, bool clampResult)
    {
        const auto saturate = [](float v) {
            return std::clamp(v, 0.0f, 1.0f);
        };
        float result = a;
        switch (static_cast<MaterialNoiseCombineMode>(mode))
        {
            case MaterialNoiseCombineMode::Mix:
                result = a + (b - a) * factor;
                break;
            case MaterialNoiseCombineMode::HeightBlend: {
                const float width = (std::max)(factor, 1e-4f);
                float t = saturate((b - a) / width * 0.5f + 0.5f);
                t = t * t * (3.0f - 2.0f * t);
                result = a + (b - a) * t;
                break;
            }
            default: {
                float op = a;
                switch (static_cast<MaterialNoiseCombineMode>(mode))
                {
                    case MaterialNoiseCombineMode::Add:
                        op = a + b;
                        break;
                    case MaterialNoiseCombineMode::Subtract:
                        op = a - b;
                        break;
                    case MaterialNoiseCombineMode::Multiply:
                        op = a * b;
                        break;
                    case MaterialNoiseCombineMode::Screen:
                        op = 1.0f - (1.0f - a) * (1.0f - b);
                        break;
                    case MaterialNoiseCombineMode::Overlay:
                        op = a < 0.5f ? 2.0f * a * b : 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
                        break;
                    case MaterialNoiseCombineMode::Min:
                        op = (std::min)(a, b);
                        break;
                    case MaterialNoiseCombineMode::Max:
                        op = (std::max)(a, b);
                        break;
                    case MaterialNoiseCombineMode::Difference:
                        op = std::fabs(a - b);
                        break;
                    default:
                        break;
                }
                result = a + (op - a) * factor;
                break;
            }
        }
        return clampResult ? saturate(result) : result;
    }

    // ---- Convert To Normal / Height（プロシージャルスタジオ ImageMaps と同じ式）
    inline constexpr int kConvertChannelCount = 7;

    inline const char* ConvertChannelName(int index)
    {
        static const char* names[kConvertChannelCount] = {"輝度", "平均", "R", "G", "B", "A", "最大"};
        return names[std::clamp(index, 0, kConvertChannelCount - 1)];
    }

    // 格納値（8 ビット画像なら sRGB 値）からチャンネルを取り出す
    inline float ConvertChannel(const float* c, int channel)
    {
        switch (channel)
        {
            case 1:
                return (c[0] + c[1] + c[2]) / 3.0f;
            case 2:
                return c[0];
            case 3:
                return c[1];
            case 4:
                return c[2];
            case 5:
                return c[3];
            case 6:
                return (std::max)({c[0], c[1], c[2]});
            default:
                return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
        }
    }

    // 高さ：反転 → (v - 0.5) * Contrast + 0.5 + Bias → 0..1
    inline float ConvertHeight(const float* c, int channel, bool invert, float contrast, float bias)
    {
        float v = std::clamp(ConvertChannel(c, channel), 0.0f, 1.0f);
        v = invert ? 1.0f - v : v;
        return std::clamp((v - 0.5f) * contrast + 0.5f + bias, 0.0f, 1.0f);
    }

    // ---- ソリッドテクスチャ
    inline const char* SolidKindName(int index)
    {
        static const char* names[] = {"フラクタルノイズ", "大理石 (Marble)", "木目 (Wood)",
                                      "御影石 (Granite)", "ボロノイ",        "フラクタル雲"};
        static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(MaterialSolidKind::Count));
        return names[std::clamp(index, 0, static_cast<int>(MaterialSolidKind::Count) - 1)];
    }

    // 3 色ランプ（スタジオの TextureColor の既定配色）
    inline void ThreeColorRamp(float t, const float* a, const float* b, const float* c, float* out)
    {
        for (int i = 0; i < 3; ++i)
        {
            out[i] = t < 0.5f ? a[i] + (b[i] - a[i]) * (t * 2.0f) : b[i] + (c[i] - b[i]) * ((t - 0.5f) * 2.0f);
        }
    }

    inline const char* SolidConvertMethodName(int index)
    {
        static const char* names[] = {"ストキャスティック（繰り返しなし）", "トライプラナー",
                                      "ボリューム（スタジオ互換）"};
        static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(MaterialSolidConvertMethod::Count));
        return names[std::clamp(index, 0, static_cast<int>(MaterialSolidConvertMethod::Count) - 1)];
    }

    // ---- オブジェクト / カメラのノードの選択肢
    // Scene Texture の種類（UE の SceneTextureId）
    inline const char* SceneTextureIdName(int index)
    {
        static const char* names[] = {"PostProcessInput0", "SceneColor", "PostProcessInput1"};
        return names[std::clamp(index, 0, 2)];
    }

    inline const char* ObjectBoundsOutputName(int index)
    {
        static const char* names[] = {"大きさ", "中心", "最小", "最大"};
        return names[std::clamp(index, 0, 3)];
    }

    inline const char* TransformVectorModeName(int index)
    {
        static const char* names[] = {"ローカル → ワールド", "ワールド → ローカル", "ワールド → ビュー",
                                      "ビュー → ワールド"};
        return names[std::clamp(index, 0, 3)];
    }

    inline const char* TransformPositionModeName(int index)
    {
        static const char* names[] = {"ローカル → ワールド", "ワールド → ローカル"};
        return names[std::clamp(index, 0, 1)];
    }

    inline const char* HeightGradientSpaceName(int index)
    {
        static const char* names[] = {"ワールド Y", "ローカル Y", "範囲内 0〜1"};
        return names[std::clamp(index, 0, 2)];
    }

    // 4x4 の順序ディザの閾値（0〜1）
    inline float BayerThreshold(int x, int y)
    {
        static const int table[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5};
        return (table[((y & 3) << 2) | (x & 3)] + 0.5f) / 16.0f;
    }

    // ---- ヘックス タイル（Heitz & Neyret 2018 の三角格子）。MaterialGraphVM.hlsli の MGVM_HexWeights と同じ
    struct HexTiles
    {
        int Vertex[3][2];
        float Weight[3];
    };

    inline HexTiles HexGrid(float u, float v)
    {
        const float sx = u * 3.4641016f;
        const float sy = v * 3.4641016f;
        const float kx = sx;
        const float ky = -0.57735027f * sx + 1.15470054f * sy;
        const int bx = static_cast<int>(floorf(kx));
        const int by = static_cast<int>(floorf(ky));
        const float tx = kx - bx;
        const float ty = ky - by;
        const float tz = 1.0f - tx - ty;
        const float s = tz < 0.0f ? 1.0f : 0.0f;
        const float s2 = 2.0f * s - 1.0f;
        const int is = static_cast<int>(s);
        HexTiles tiles;
        tiles.Weight[0] = -tz * s2;
        tiles.Weight[1] = s - ty * s2;
        tiles.Weight[2] = s - tx * s2;
        tiles.Vertex[0][0] = bx + is;
        tiles.Vertex[0][1] = by + is;
        tiles.Vertex[1][0] = bx + is;
        tiles.Vertex[1][1] = by + 1 - is;
        tiles.Vertex[2][0] = bx + 1 - is;
        tiles.Vertex[2][1] = by + is;
        float total = 0.0f;
        for (float& w : tiles.Weight)
        {
            w = powf((std::max)(w, 0.0f), 4.0f); // 境界を締めて、混ぜた部分のコントラスト低下を抑える
            total += w;
        }
        for (float& w : tiles.Weight)
        {
            w /= (std::max)(total, 1e-6f);
        }
        return tiles;
    }

    inline float Unary(Kind kind, float x)
    {
        switch (kind)
        {
            case Kind::Abs:
                return fabsf(x);
            case Kind::Ceil:
                return ceilf(x);
            case Kind::Floor:
                return floorf(x);
            case Kind::Frac:
                return x - floorf(x);
            case Kind::Round:
                return roundf(x);
            case Kind::Truncate:
                return truncf(x);
            case Kind::Sign:
                return x > 0.0f ? 1.0f : (x < 0.0f ? -1.0f : 0.0f);
            case Kind::OneMinus:
                return 1.0f - x;
            case Kind::Saturate:
                return std::clamp(x, 0.0f, 1.0f);
            // 定義域の外の入力でも有限の値にする。NaN は描画では黒点やブルームの破綻になる（HLSL 側も同じ）
            case Kind::SquareRoot:
                return sqrtf((std::max)(x, 0.0f));
            case Kind::Sine:
                return sinf(x);
            case Kind::Cosine:
                return cosf(x);
            case Kind::Tangent:
                return tanf(x);
            case Kind::Arcsine:
                return asinf(std::clamp(x, -1.0f, 1.0f));
            case Kind::Arccosine:
                return acosf(std::clamp(x, -1.0f, 1.0f));
            case Kind::Arctangent:
                return atanf(x);
            case Kind::Exponential:
                return expf(x);
            case Kind::Logarithm2:
                return log2f((std::max)(x, 1e-8f));
            case Kind::Logarithm10:
                return log10f((std::max)(x, 1e-8f));
            case Kind::Exponential2:
                return exp2f(std::clamp(x, -126.0f, 126.0f));
            default: // DDX / DDY は CPU では 0
                return 0.0f;
        }
    }

    inline float Binary(Kind kind, float a, float b)
    {
        switch (kind)
        {
            case Kind::Power: { // 負の底は整数の指数だけ定義される。それ以外は 0（MG_SafePow と同じ）
                const float value = powf(a, b);
                return std::isnan(value) || (a == 0.0f && b < 0.0f) ? 0.0f : value;
            }
            case Kind::Min:
                return (std::min)(a, b);
            case Kind::Max:
                return (std::max)(a, b);
            case Kind::Fmod:
                return b == 0.0f ? 0.0f : fmodf(a, b);
            case Kind::Step: // UE の Step(Y, X) = X >= Y ? 1 : 0（HLSL の step(y, x) と同じ）
                return b >= a ? 1.0f : 0.0f;
            case Kind::Arctangent2: // 原点の角度は 0 とする
                return a == 0.0f && b == 0.0f ? 0.0f : atan2f(a, b);
            default:
                return 0.0f;
        }
    }

    inline std::string UnaryHlsl(Kind kind, const std::string& x)
    {
        if (kind == Kind::Logarithm10)
        {
            return "log10(max(" + x + ",1e-8))";
        }
        if (kind == Kind::Exponential2)
        {
            return "exp2(clamp(" + x + ",-126,126))";
        }
        switch (kind)
        {
            case Kind::Abs:
                return "abs(" + x + ")";
            case Kind::Ceil:
                return "ceil(" + x + ")";
            case Kind::Floor:
                return "floor(" + x + ")";
            case Kind::Frac:
                return "frac(" + x + ")";
            case Kind::Round:
                return "round(" + x + ")";
            case Kind::Truncate:
                return "trunc(" + x + ")";
            case Kind::Sign:
                return "sign(" + x + ")";
            case Kind::OneMinus:
                return "(1-(" + x + "))";
            case Kind::Saturate:
                return "saturate(" + x + ")";
            case Kind::SquareRoot:
                return "sqrt(max(" + x + ",0))";
            case Kind::Sine:
                return "sin(" + x + ")";
            case Kind::Cosine:
                return "cos(" + x + ")";
            case Kind::Tangent:
                return "tan(" + x + ")";
            case Kind::Arcsine:
                return "asin(clamp(" + x + ",-1,1))";
            case Kind::Arccosine:
                return "acos(clamp(" + x + ",-1,1))";
            case Kind::Arctangent:
                return "atan(" + x + ")";
            case Kind::Exponential:
                return "exp(" + x + ")";
            case Kind::Logarithm2:
                return "log2(max(" + x + ",1e-8))";
            case Kind::DDX:
                return "ddx(" + x + ")";
            case Kind::DDY:
                return "ddy(" + x + ")";
            default:
                return x;
        }
    }

    inline std::string BinaryHlsl(Kind kind, const std::string& a, const std::string& b)
    {
        switch (kind)
        {
            case Kind::Power:
                return "MG_SafePow(" + a + "," + b + ")";
            case Kind::Min:
                return "min(" + a + "," + b + ")";
            case Kind::Max:
                return "max(" + a + "," + b + ")";
            case Kind::Fmod:
                return "MG_SafeFmod(" + a + "," + b + ")";
            case Kind::Step:
                return "step(" + a + "," + b + ")";
            case Kind::Arctangent2:
                return "MG_SafeAtan2(" + a + "," + b + ")";
            default:
                return a;
        }
    }

    // ---- Noise（値ノイズ）。HLSL 側の MG_Noise と同じ計算
    inline float Hash(float x, float y, float z)
    {
        auto frac = [](float v) {
            return v - floorf(v);
        };
        x = frac(x * 0.3183099f + 0.1f) * 17.0f;
        y = frac(y * 0.3183099f + 0.1f) * 17.0f;
        z = frac(z * 0.3183099f + 0.1f) * 17.0f;
        return frac(x * y * z * (x + y + z));
    }

    inline float Noise(float x, float y, float z)
    {
        const float ix = floorf(x), iy = floorf(y), iz = floorf(z);
        float fx = x - ix, fy = y - iy, fz = z - iz;
        fx = fx * fx * (3.0f - 2.0f * fx);
        fy = fy * fy * (3.0f - 2.0f * fy);
        fz = fz * fz * (3.0f - 2.0f * fz);
        auto lerp = [](float a, float b, float t) {
            return a + (b - a) * t;
        };
        auto h = [&](float dx, float dy, float dz) {
            return Hash(ix + dx, iy + dy, iz + dz);
        };
        return lerp(lerp(lerp(h(0, 0, 0), h(1, 0, 0), fx), lerp(h(0, 1, 0), h(1, 1, 0), fx), fy),
                    lerp(lerp(h(0, 0, 1), h(1, 0, 1), fx), lerp(h(0, 1, 1), h(1, 1, 1), fx), fy), fz);
    }

    inline float SphereMask(float distance, float radius, float hardness)
    {
        const float d = distance / (std::max)(radius, 1e-5f);
        return std::clamp((1.0f - d) / (std::max)(1.0f - hardness, 1e-5f), 0.0f, 1.0f);
    }

    // ---- 2026-11 追加ノードの CPU 実装（HLSL 側の MG_* と同じ計算）
    inline float Frac(float v)
    {
        return v - floorf(v);
    }

    inline float Saturate(float v)
    {
        return std::clamp(v, 0.0f, 1.0f);
    }

    inline float FadeOutside(float distance, float feather)
    {
        const float t = Saturate(distance / (std::max)(feather, 1e-5f));
        return 1.0f - t * t * (3.0f - 2.0f * t);
    }

    // Blend（Photoshop 系の描画モード）。a = Base, b = Blend（各成分 0〜1 想定）
    inline float BlendChannel(int mode, float a, float b)
    {
        switch (static_cast<MaterialBlendMode>(mode))
        {
            case MaterialBlendMode::Multiply:
                return a * b;
            case MaterialBlendMode::Screen:
                return 1.0f - (1.0f - a) * (1.0f - b);
            case MaterialBlendMode::Overlay:
                return a < 0.5f ? 2.0f * a * b : 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
            case MaterialBlendMode::SoftLight:
                return b < 0.5f ? 2.0f * a * b + a * a * (1.0f - 2.0f * b)
                                : sqrtf((std::max)(a, 0.0f)) * (2.0f * b - 1.0f) + 2.0f * a * (1.0f - b);
            case MaterialBlendMode::HardLight:
                return b < 0.5f ? 2.0f * a * b : 1.0f - 2.0f * (1.0f - a) * (1.0f - b);
            case MaterialBlendMode::ColorDodge:
                return (std::min)(a / (std::max)(1.0f - b, 1e-5f), 1.0f);
            case MaterialBlendMode::ColorBurn:
                return 1.0f - (std::min)((1.0f - a) / (std::max)(b, 1e-5f), 1.0f);
            case MaterialBlendMode::LinearDodge:
                return a + b;
            case MaterialBlendMode::LinearBurn:
                return a + b - 1.0f;
            case MaterialBlendMode::Difference:
                return fabsf(a - b);
            case MaterialBlendMode::Darken:
                return (std::min)(a, b);
            case MaterialBlendMode::Lighten:
                return (std::max)(a, b);
            case MaterialBlendMode::Subtract:
                return a - b;
            default: // Normal
                return b;
        }
    }

    inline const char* BlendModeName(int mode)
    {
        static const char* names[] = {"Normal",     "Multiply",    "Screen",     "Overlay",      "Soft Light",
                                      "Hard Light", "Color Dodge", "Color Burn", "Linear Dodge", "Linear Burn",
                                      "Difference", "Darken",      "Lighten",    "Subtract"};
        return mode >= 0 && mode < static_cast<int>(MaterialBlendMode::Count) ? names[mode] : names[0];
    }

    inline void RgbToHsv(const float* rgb, float* hsv)
    {
        const float maxValue = (std::max)({rgb[0], rgb[1], rgb[2]});
        const float minValue = (std::min)({rgb[0], rgb[1], rgb[2]});
        const float delta = maxValue - minValue;
        float hue = 0.0f;
        if (delta > 1e-6f)
        {
            if (maxValue == rgb[0])
            {
                hue = (rgb[1] - rgb[2]) / delta;
            }
            else if (maxValue == rgb[1])
            {
                hue = 2.0f + (rgb[2] - rgb[0]) / delta;
            }
            else
            {
                hue = 4.0f + (rgb[0] - rgb[1]) / delta;
            }
            hue = Frac(hue / 6.0f);
        }
        hsv[0] = hue;
        hsv[1] = maxValue > 1e-6f ? delta / maxValue : 0.0f;
        hsv[2] = maxValue;
    }

    inline void HsvToRgb(const float* hsv, float* rgb)
    {
        for (int i = 0; i < 3; ++i)
        {
            const float k = Frac(hsv[0] + (3.0f - static_cast<float>(i)) / 3.0f) * 6.0f; // r:k=h+1, g:h+2/3, b:h+1/3
            const float p = Saturate(fabsf(k - 3.0f) - 1.0f);
            rgb[i] = hsv[2] * (1.0f + (p - 1.0f) * hsv[1]);
        }
    }

    inline float HashCell(float x, float y, float k)
    {
        return Hash(x, y, k + 0.5f);
    }

    // Voronoi（F1 距離 / セル値）。uv はスケール済みの座標
    inline float Voronoi(float u, float v, float jitter, bool cellValue)
    {
        const float cx = floorf(u), cy = floorf(v);
        float best = 1e9f;
        float bestValue = 0.0f;
        for (int j = -1; j <= 1; ++j)
        {
            for (int i = -1; i <= 1; ++i)
            {
                const float gx = cx + static_cast<float>(i), gy = cy + static_cast<float>(j);
                const float px = gx + 0.5f + (HashCell(gx, gy, 1.0f) - 0.5f) * jitter;
                const float py = gy + 0.5f + (HashCell(gx, gy, 2.0f) - 0.5f) * jitter;
                const float dx = px - u, dy = py - v;
                const float d = dx * dx + dy * dy;
                if (d < best)
                {
                    best = d;
                    bestValue = HashCell(gx, gy, 3.0f);
                }
            }
        }
        return cellValue ? bestValue : sqrtf(best);
    }

    // 黒体放射の色（線形 RGB、Tanner Helland の近似を線形化）
    inline void BlackBody(float kelvin, float* rgb)
    {
        const float t = std::clamp(kelvin, 1000.0f, 40000.0f) / 100.0f;
        float r, g, b;
        if (t <= 66.0f)
        {
            r = 255.0f;
            g = 99.4708025861f * logf(t) - 161.1195681661f;
            b = t <= 19.0f ? 0.0f : 138.5177312231f * logf(t - 10.0f) - 305.0447927307f;
        }
        else
        {
            r = 329.698727446f * powf(t - 60.0f, -0.1332047592f);
            g = 288.1221695283f * powf(t - 60.0f, -0.0755148492f);
            b = 255.0f;
        }
        const float srgb[3] = {Saturate(r / 255.0f), Saturate(g / 255.0f), Saturate(b / 255.0f)};
        for (int i = 0; i < 3; ++i)
        {
            rgb[i] = srgb[i] <= 0.04045f ? srgb[i] / 12.92f : powf((srgb[i] + 0.055f) / 1.055f, 2.4f);
        }
    }

    inline float RenderSoftBand(float value, float center, float halfWidth, float feather)
    {
        const float t = std::clamp(
            (std::abs(value - center) - (std::max)(halfWidth, 0.0f)) / (std::max)(feather, 1e-5f), 0.0f, 1.0f);
        return 1.0f - t * t * (3.0f - 2.0f * t);
    }

    inline float RenderRadialPulse(const float* position, float phase, float frequency, float halfWidth)
    {
        const float distance =
            std::sqrt(position[0] * position[0] + position[1] * position[1] + position[2] * position[2]);
        const float wave = distance * frequency - phase + 0.5f;
        return RenderSoftBand(wave - std::floor(wave), 0.5f, std::clamp(halfWidth, 0.0f, 0.5f), 0.05f);
    }

    inline const char* HlslHelpers()
    {
        // 0 での割り算や負の数の累乗を、CPU（Binary / SafeDivide）と同じ有限の値にする。
        // ベクトルの条件演算子は HLSL 2021 で使えないので、step / sign で選ぶ。MGVM_Safe* と同じ式
        return "#define MG_SAFE_MATH(T) \\\n"
               "T MG_SafeDivide(T a,T b){T m=step(1e-8,abs(b));return m*a/(b+(1-m));} \\\n"
               "T MG_SafeFmod(T a,T b){T m=abs(sign(b));return m*fmod(a,b+(1-m));} \\\n"
               "T MG_SafeAtan2(T y,T x){T m=max(abs(sign(y)),abs(sign(x)));return atan2(y,x+(1-m));} \\\n"
               "T MG_SafePow(T x,T y){T w=round(y);T n=1-abs(sign(y-w));T odd=2*frac(abs(w)*0.5);T nz=abs(sign(x)); \\\n"
               "  T r=nz*pow(abs(x)+(1-nz),y)+(1-nz)*(1-abs(sign(y)));return r*lerp(1,n*(1-2*odd),saturate(-sign(x)));}\n"
               "MG_SAFE_MATH(float) MG_SAFE_MATH(float2) MG_SAFE_MATH(float3) MG_SAFE_MATH(float4)\n"
               "float2 MG_ParallaxUV(Texture2D<float4> tex,SamplerState samplerState,float2 uv,float3 view,float depth,float count) { "
               "if(view.z<=0||depth<=0) return uv; int steps=(int)clamp(count,8,64); "
               "float2 delta=view.xy*clamp(depth,0,0.2)/max(view.z,0.1)/steps; "
               "float previous=0; for(int i=0;i<=steps;++i) { float2 sampleUV=uv-delta*i; "
               "float difference=(float)i/steps-(1-saturate(tex.SampleLevel(samplerState,sampleUV,0).r)); "
               "if(difference>=0) return sampleUV+delta*saturate(difference/max(difference-previous,1e-5)); "
               "previous=difference; } return uv-delta*steps; }\n"
               "float MG_LiveToonFaceShadow(float left,float right,float3 light,float softness) { "
               "float front=light.z/max(length(light.xz),1e-5); float sdf=light.x<0?left:right; "
               "float edge=0.5-0.5*front; float w=max(softness,1e-5); return 1-smoothstep(edge-w,edge+w,sdf); }\n"
               "float MG_LiveToonHairHighlight(float3 strand,float3 view,float3 light,float shift,float width,float softness) { "
               "float3 halfVector=view+light; float d=abs(dot(strand,halfVector)/max(length(strand)*length(halfVector),1e-5)-shift); "
               "float w=max(width,0); return 1-smoothstep(w,w+max(softness,1e-5),d); }\n"
               "float2 MG_FlipbookUV(float2 uv,float columns,float rows,float frame) { "
               "float2 grid=max(floor(float2(columns,rows)),1); frame=clamp(floor(frame),0,grid.x*grid.y-1); "
               "return (uv+float2(fmod(frame,grid.x),floor(frame/grid.x)))/grid; }\n"
               "float2 MG_DissolveEdge(float mask,float progress,float width) { float d=mask-progress; "
               "float keep=step(0,d); return float2(keep,keep*(1-saturate(d/max(width,1e-5)))); }\n"
               "float3 MG_AtlasFrameBlend(float frame,float count) { count=max(1,floor(count)); "
               "float wrapped=frame-count*floor(frame/count); float first=floor(wrapped); "
               "return float3(first,fmod(first+1,count),frac(wrapped)); }\n"
               "float3 MG_DeriveNormalZ(float2 xy) { return float3(xy,sqrt(max(0,1-dot(xy,xy)))); }\n"
               "float MG_PingPong(float cycles) { return 1-abs(2*frac(cycles)-1); }\n"
               "float MG_RenderSoftBand(float v,float c,float w,float f) { float t=saturate((abs(v-c)-max(w,0))/max(f,1e-5)); return 1-t*t*(3-2*t); }\n"
               "float MG_RenderRadialPulse(float3 p,float phase,float f,float w) { return MG_RenderSoftBand(frac(length(p)*f-phase+0.5),0.5,clamp(w,0,0.5),0.05); }\n"
               "float2 MG_RenderFlowUV(float2 uv,float2 flow,float t,float d) { return uv+flow*t+sin(float2(uv.y*6.283185307+t,uv.x*6.283185307-t))*d; }\n"
               "float3 MG_ReflectVector(float3 i,float3 n) { float q=dot(n,n); return q>1e-8?i-2*dot(i,n)*n/q:i; }\n"
               "float MG_Hash(float3 p) { p = frac(p * 0.3183099 + 0.1) * 17.0; return frac(p.x * p.y * p.z * (p.x + "
               "p.y + p.z)); }\n"
               "float MG_Noise(float3 x) { float3 i = floor(x); float3 f = frac(x); f = f * f * (3.0 - 2.0 * f);\n"
               "  return lerp(lerp(lerp(MG_Hash(i), MG_Hash(i + float3(1,0,0)), f.x), lerp(MG_Hash(i + float3(0,1,0)), "
               "MG_Hash(i + float3(1,1,0)), f.x), f.y),\n"
               "              lerp(lerp(MG_Hash(i + float3(0,0,1)), MG_Hash(i + float3(1,0,1)), f.x), lerp(MG_Hash(i + "
               "float3(0,1,1)), MG_Hash(i + float3(1,1,1)), f.x), f.y), f.z); }\n"
               "float2 MG_Rotate(float2 uv, float2 center, float angle) { float s = sin(angle); float c = cos(angle); "
               "float2 d = uv - center; return center + float2(d.x * c - d.y * s, d.x * s + d.y * c); }\n"
               "float MG_SphereMask(float3 a, float3 b, float radius, float hardness) { float d = distance(a, b) / "
               "max(radius, 1e-5); return saturate((1.0 - d) / max(1.0 - hardness, 1e-5)); }\n"
               // ---- 2026-11 追加ノード
               "float3 MG_Blend(int mode, float3 a, float3 b) {\n"
               "  float3 screen2 = 1-2*(1-a)*(1-b); float3 overlay = lerp(2*a*b, screen2, step(0.5, a)); float3 hard = lerp(2*a*b, screen2, step(0.5, b));\n"
               "  float3 soft = lerp(2*a*b + a*a*(1-2*b), sqrt(max(a,0))*(2*b-1) + 2*a*(1-b), step(0.5, b));\n"
               "  float3 dodge = min(a / max(1-b,1e-5), 1); float3 burn = 1 - min((1-a) / max(b,1e-5), 1);\n"
               "  switch (mode) { case 1: return a*b; case 2: return 1-(1-a)*(1-b); case 3: return overlay; case 4: return soft;\n"
               "    case 5: return hard; case 6: return dodge; case 7: return burn; case 8: return a+b; case 9: return a+b-1;\n"
               "    case 10: return abs(a-b); case 11: return min(a,b); case 12: return max(a,b); case 13: return a-b; default: return b; } }\n"
               "float3 MG_RgbToHsv(float3 c) { float mx = max(c.r,max(c.g,c.b)); float mn = min(c.r,min(c.g,c.b)); float d = mx-mn; float h = 0;\n"
               "  if (d > 1e-6) { h = mx == c.r ? (c.g-c.b)/d : (mx == c.g ? 2+(c.b-c.r)/d : 4+(c.r-c.g)/d); h = frac(h/6); }\n"
               "  return float3(h, mx > 1e-6 ? d/mx : 0, mx); }\n"
               "float3 MG_HsvToRgb(float3 c) { float3 k = frac(c.x + float3(1.0, 2.0/3.0, 1.0/3.0)) * 6; float3 p = saturate(abs(k-3)-1);\n"
               "  return c.z * (1 + (p-1) * c.y); }\n"
               "float3 MG_HueShift(float3 c, float shift) { float3 hsv = MG_RgbToHsv(c); hsv.x = frac(hsv.x + shift); return MG_HsvToRgb(hsv); }\n"
               "float MG_HashCell(float2 c, float k) { return MG_Hash(float3(c, k + 0.5)); }\n"
               "float MG_Voronoi(float2 uv, float jitter, int cellValue) { float2 c = floor(uv); float best = 1e9; float value = 0;\n"
               "  [unroll] for (int j = -1; j <= 1; ++j) [unroll] for (int i = -1; i <= 1; ++i) { float2 g = c + float2(i,j);\n"
               "    float2 p = g + 0.5 + (float2(MG_HashCell(g,1), MG_HashCell(g,2)) - 0.5) * jitter; float2 d = p - uv; float dd = dot(d,d);\n"
               "    if (dd < best) { best = dd; value = MG_HashCell(g,3); } }\n"
               "  return cellValue != 0 ? value : sqrt(best); }\n"
               "float3 MG_NormalFromHeight(float h, float2 uv, float strength) { float2 dh = float2(ddx(h), ddy(h)); float2 dx = ddx(uv); float2 dy = ddy(uv);\n"
               "  float det = dx.x*dy.y - dx.y*dy.x; if (abs(det) < 1e-12) return float3(0,0,1);\n"
               "  float dhdu = (dh.x*dy.y - dh.y*dx.y) / det; float dhdv = (dh.y*dx.x - dh.x*dy.x) / det;\n"
               "  return normalize(float3(-dhdu*strength, -dhdv*strength, 1)); }\n"
               "float3 MG_BlendAngleCorrectedNormals(float3 base, float3 detail) { float3 t = base + float3(0,0,1); float3 u = detail * float3(-1,-1,1);\n"
               "  return normalize(t * dot(t,u) / max(t.z,1e-5) - u); }\n"
               "float3 MG_RotateAboutAxis(float3 axis, float angle, float3 pivot, float3 position) { axis = normalize(axis);\n"
               "  float3 closest = pivot + axis * dot(axis, position - pivot); float3 u = position - closest; float3 v = cross(axis, u);\n"
               "  float a = angle * 6.28318531; return closest + u * cos(a) + v * sin(a) - position; }\n"
               "float MG_NoiseCombine(int mode, float a, float b, float factor, int clampResult) { float result = a;\n"
               "  if (mode == 0) { result = lerp(a, b, factor); }\n"
               "  else if (mode == 9) { float t = saturate((b - a) / max(factor, 1e-4) * 0.5 + 0.5); t = t * t * (3 - 2 * t); result = lerp(a, b, t); }\n"
               "  else { float op = a; if (mode == 1) op = a + b; else if (mode == 2) op = a - b; else if (mode == 3) op = a * b;\n"
               "    else if (mode == 4) op = 1 - (1 - a) * (1 - b); else if (mode == 5) op = a < 0.5 ? 2 * a * b : 1 - 2 * (1 - a) * (1 - b);\n"
               "    else if (mode == 6) op = min(a, b); else if (mode == 7) op = max(a, b); else if (mode == 8) op = abs(a - b);\n"
               "    result = lerp(a, op, factor); }\n"
               "  return clampResult != 0 ? saturate(result) : result; }\n"
               "float MG_ConvertHeight(float4 c, int channel, int invert, float contrast, float bias) {\n"
               "  float v = channel == 1 ? (c.r + c.g + c.b) / 3 : channel == 2 ? c.r : channel == 3 ? c.g : channel == 4 ? c.b :\n"
               "            channel == 5 ? c.a : channel == 6 ? max(c.r, max(c.g, c.b)) : dot(c.rgb, float3(0.2126, 0.7152, 0.0722));\n"
               "  v = saturate(v); v = invert != 0 ? 1 - v : v; return saturate((v - 0.5) * contrast + 0.5 + bias); }\n"
               "float MG_ConvertTap(Texture2D<float4> t, SamplerState s, float2 uv, int channel, int invert, float contrast, float bias) {\n"
               "  return MG_ConvertHeight(t.SampleLevel(s, uv, 0), channel, invert, contrast, bias); }\n"
               "float3 MG_ConvertNormal(Texture2D<float4> t, SamplerState s, float2 uv, int channel, int invert, float contrast, float bias,\n"
               "  float strength, float radius, int sobel) { float r = max(radius, 1e-5); float dx, dy;\n"
               "  float l = MG_ConvertTap(t, s, uv + float2(-r, 0), channel, invert, contrast, bias); float rr = MG_ConvertTap(t, s, uv + float2(r, 0), channel, invert, contrast, bias);\n"
               "  float u = MG_ConvertTap(t, s, uv + float2(0, -r), channel, invert, contrast, bias); float d = MG_ConvertTap(t, s, uv + float2(0, r), channel, invert, contrast, bias);\n"
               "  if (sobel != 0) {\n"
               "    float lu = MG_ConvertTap(t, s, uv + float2(-r, -r), channel, invert, contrast, bias); float ru = MG_ConvertTap(t, s, uv + float2(r, -r), channel, invert, contrast, bias);\n"
               "    float ld = MG_ConvertTap(t, s, uv + float2(-r, r), channel, invert, contrast, bias); float rd = MG_ConvertTap(t, s, uv + float2(r, r), channel, invert, contrast, bias);\n"
               "    dx = ((ru - lu) + (rr - l) * 2 + (rd - ld)) * 0.25; dy = ((ld - lu) + (d - u) * 2 + (rd - ru)) * 0.25; }\n"
               "  else { dx = rr - l; dy = d - u; }\n"
               "  return normalize(float3(-dx * strength, -dy * strength, 1)); }\n"
               "float3 MG_ThreeColorRamp(float t, float3 a, float3 b, float3 c) { return t < 0.5 ? lerp(a, b, t * 2) : lerp(b, c, (t - 0.5) * 2); }\n"
               "float3 MG_HeightColorRamp(float y, float start, float end, float3 low, float3 mid, float3 high) {\n"
               "  float span = end - start; float t = abs(span) > 1e-8 ? saturate((y - start) / span) : 0;\n"
               "  return MG_ThreeColorRamp(t, low, mid, high); }\n"
               "float MG_HeightBandMask(float y, float bottom, float top, float feather) {\n"
               "  float distance = max(min(bottom, top) - y, y - max(bottom, top));\n"
               "  return 1 - smoothstep(0, max(feather, 1e-5), distance); }\n"
               "float MG_WorldBoxMask(float3 p, float3 center, float3 halfExtents, float feather) {\n"
               "  float3 outside = max(abs(p - center) - max(halfExtents, 0), 0);\n"
               "  return 1 - smoothstep(0, max(feather, 1e-5), length(outside)); }\n"
               "float MG_WorldChecker(float3 p, float size) {\n"
               "  float3 cell = floor(p / max(abs(size), 1e-5));\n"
               "  return 2 * frac(0.5 * (cell.x + cell.y + cell.z)); }\n"
               "float MG_LoopPhase(float time, float period, float phase) { return frac(time / max(period, 1e-5) + phase); }\n"
               "float MG_SinePulse(float time, float period, float phase) {\n"
               "  return 0.5 * (1 - cos(6.283185307 * MG_LoopPhase(time, period, phase))); }\n"
               "float MG_SteppedTime(float time, float stepDuration) {\n"
               "  float interval = max(stepDuration, 1e-5); return floor(time / interval) * interval; }\n"
               "float4 MG_Levels(float4 value, float blackIn, float whiteIn, float gamma, float blackOut, float whiteOut) {\n"
               "  float4 t = saturate((value - blackIn) / max(whiteIn - blackIn, 1e-5));\n"
               "  return blackOut + (whiteOut - blackOut) * pow(t, rcp(max(gamma, 1e-4))); }\n"
               "float MG_ColorMask(float3 color, float3 targetColor, float tolerance, float feather) {\n"
               "  float delta = distance(color, targetColor) - max(tolerance, 0);\n"
               "  return 1 - smoothstep(0, max(feather, 1e-5), delta); }\n"
               "float3 MG_NormalStrength(float3 n, float strength) {\n"
               "  n.xy *= max(strength, 0);\n"
               "  return dot(n, n) > 1e-16 ? normalize(n) : float3(0, 0, 1); }\n"
               "float4 MG_SolidTriplanar(Texture2D<float4> t, SamplerState s, float3 p, float3 n, float sharpness) {\n"
               "  float3 w = pow(abs(n) + 1e-5, max(sharpness, 0.01)); w /= dot(w, 1);\n"
               "  return t.Sample(s, p.yz) * w.x + t.Sample(s, p.xz) * w.y + t.Sample(s, p.xy) * w.z; }\n"
               "float MG_SlopeMask(float3 n, float3 up, float threshold, float softness) { float s = max(softness, 1e-4);\n"
               "  float t = saturate((dot(n, normalize(up)) - (threshold - s)) / (2 * s)); return t * t * (3 - 2 * t); }\n"
               "float MG_HeightLerpAlpha(float height, float phase, float contrast) {\n"
               "  float x = saturate(height + phase * 2 - 1); return saturate(lerp(-contrast, 1 + contrast, x)); }\n"
               "float3 MG_ColorAdjust(float3 c, float brightness, float contrast, float saturation) {\n"
               "  c = (c * brightness - 0.5) * contrast + 0.5; float l = dot(c, float3(0.2126, 0.7152, 0.0722)); return lerp(l.xxx, c, saturation); }\n"
               "float MG_Bayer(float2 pixel) { uint2 p = (uint2)pixel & 3u; uint t[16] = {0,8,2,10,12,4,14,6,3,11,1,9,15,7,13,5};\n"
               "  return (t[(p.y << 2) | p.x] + 0.5) / 16.0; }\n"
               "float3 MG_BlackBody(float kelvin) { float t = clamp(kelvin, 1000, 40000) / 100; float3 c;\n"
               "  if (t <= 66) c = float3(255, 99.4708025861*log(t) - 161.1195681661, t <= 19 ? 0 : 138.5177312231*log(t-10) - 305.0447927307);\n"
               "  else c = float3(329.698727446*pow(t-60,-0.1332047592), 288.1221695283*pow(t-60,-0.0755148492), 255);\n"
               "  c = saturate(c / 255); return lerp(pow((c + 0.055) / 1.055, 2.4), c / 12.92, step(c, 0.04045)); }\n"
               "float4 MG_UnpackNormal(float4 v) { float3 n = v.xyz * 2 - 1; if (v.z <= 0) n.z = sqrt(saturate(1 - dot(n.xy,n.xy))); return float4(n, 1); }\n"
               "float4 MG_FlowMap(Texture2D<float4> t, SamplerState s, float2 uv, float2 flow, float time,\n"
               "                  float speed, float strength, float phaseOffset, bool normalMap) {\n"
               "  float phaseA = frac(time * speed + phaseOffset);\n"
               "  float phaseB = frac(phaseA + 0.5);\n"
               "  float2 displacement = (flow * 2 - 1) * strength;\n"
               "  float2 uvA = uv - displacement * (phaseA - 0.5);\n"
               "  float2 uvB = uv - displacement * (phaseB - 0.5);\n"
               "  // Each phase has zero weight where its UV resets. Use base UV gradients across the reset.\n"
               "  float weightA = smoothstep(0, 1, 1 - abs(2 * phaseA - 1));\n"
               "#if defined(MG_VM_STANDALONE) || defined(SHADER_VISIBILITY_RESOLVE)\n"
               "  float4 a = t.SampleLevel(s, uvA, 0);\n"
               "  float4 b = t.SampleLevel(s, uvB, 0);\n"
               "#else\n"
               "  float2 dx = ddx(uv), dy = ddy(uv);\n"
               "  float4 a = t.SampleGrad(s, uvA, dx, dy);\n"
               "  float4 b = t.SampleGrad(s, uvB, dx, dy);\n"
               "#endif\n"
               "  if (normalMap) {\n"
               "    float3 n = lerp(MG_UnpackNormal(b).xyz, MG_UnpackNormal(a).xyz, weightA);\n"
               "    return float4(MG_NormalStrength(n, 1), 1);\n"
               "  }\n"
               "  return lerp(b, a, weightA);\n"
               "}\n";
    }
} // namespace MaterialGraphMath
