#pragma once
// 画像から高さマップ・法線マップを作る CPU 処理。D3D に依存しない。
// ヘッダーのみで完結させ、プロジェクトへの .cpp 追加を不要にしている。
// エンジンのプリコンパイル済みヘッダーは std / DirectX をグローバルへ導入するため、
// ここでは修飾名だけを使い、短い名前を外へ漏らさない。
#include "proceduralstudio.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <thread>
#include <vector>

namespace ProcStudio
{
    // 高さの元にするチャンネル。値はファイルに格納された値（8 ビット画像なら sRGB 値）を使う。
    enum class HeightChannel
    {
        Luminance, // Rec.709 輝度
        Average,
        Red,
        Green,
        Blue,
        Alpha,
        Max,
        Count
    };

    enum class NormalFilter
    {
        CentralDifference, // 隣接 2 画素。最も鋭い。
        Sobel,             // 3x3。ノイズに強い。
        Scharr,            // 3x3。回転に対する誤差が小さい。
        Count
    };

    struct ImageMapParams
    {
        // 高さ。
        HeightChannel Channel = HeightChannel::Luminance;
        bool Invert = false;
        float BlurRadius = 0.0f;     // 元画像のピクセル単位（ガウスの σ 相当）。0 で無効。
        float HighPassRadius = 0.0f; // 元画像のピクセル単位。0 で無効。照明ムラなど大きな明暗を除去する。
        bool AutoLevels = false;     // 最小値〜最大値を 0〜1 へ引き伸ばす。
        float Contrast = 1.0f;       // プロシージャルと同じ式: (v - 0.5) * Contrast + 0.5 + Bias
        float Bias = 0.0f;
        float Gamma = 1.0f;          // 最後に v^Gamma。
        // 法線。
        float NormalStrength = 8.0f; // 元画像の隣接画素差に掛ける係数。
        NormalFilter Filter = NormalFilter::Sobel;
        bool FlipY = false;          // false: OpenGL (+Y)。プロシージャルの法線出力と同じ規約。true: DirectX (-Y)。
        bool Tileable = true;        // 端を折り返して参照する。false なら端をクランプ。
    };

    struct ImageMaps
    {
        Image Height; // RGB に同じ高さ、A = 1。
        Image Normal; // 接空間法線を 0〜1 にエンコード。
    };

    namespace ImageMapDetail
    {
        inline void ParallelRows(int count, const std::function<void(int)>& body)
        {
            const int workers = std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, 32);
            if (count < 16 || workers == 1)
            {
                for (int i = 0; i < count; ++i)
                {
                    body(i);
                }
                return;
            }
            const int activeWorkers = (std::min)(workers, count);
            std::vector<std::thread> threads;
            threads.reserve(static_cast<size_t>(activeWorkers - 1));
            for (int w = 0; w < activeWorkers - 1; ++w)
            {
                const int start = static_cast<int>((static_cast<int64_t>(count) * w) / activeWorkers);
                const int end = static_cast<int>((static_cast<int64_t>(count) * (w + 1)) / activeWorkers);
                threads.emplace_back([&, start, end] {
                    for (int i = start; i < end; ++i)
                    {
                        body(i);
                    }
                });
            }
            const int mainStart = static_cast<int>((static_cast<int64_t>(count) * (activeWorkers - 1)) / activeWorkers);
            for (int i = mainStart; i < count; ++i)
            {
                body(i);
            }
            for (auto& thread : threads)
            {
                thread.join();
            }
        }

        inline int Index(int i, int n, bool wrap)
        {
            if (static_cast<uint32_t>(i) < static_cast<uint32_t>(n))
            {
                return i;
            }
            if (wrap)
            {
                const int r = i % n;
                if (r < 0)
                {
                    return r + n;
                }
                return r;
            }
            return std::clamp(i, 0, n - 1);
        }

        inline float LinearToSrgb(float v)
        {
            v = std::clamp(v, 0.0f, 1.0f);
            if (v <= 0.0031308f)
            {
                return v * 12.92f;
            }
            return 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f;
        }

        // 水平 1 行の箱型ぼかし（O(n)）。内側区間は境界チェックと剰余計算を省く。
        inline void BoxLineHorizontal(const float* src, float* dst, int n, int radius, bool wrap)
        {
            const float inv = 1.0f / static_cast<float>(radius * 2 + 1);
            float sum = 0.0f;
            for (int k = -radius; k <= radius; ++k)
            {
                sum += src[Index(k, n, wrap)];
            }
            const int interiorStart = (std::min)(radius, n);
            const int interiorEnd = (std::max)(interiorStart, n - radius - 1);
            for (int i = 0; i < interiorStart; ++i)
            {
                dst[i] = sum * inv;
                sum += src[Index(i + radius + 1, n, wrap)];
                sum -= src[Index(i - radius, n, wrap)];
            }
            for (int i = interiorStart; i < interiorEnd; ++i)
            {
                dst[i] = sum * inv;
                sum += src[i + radius + 1] - src[i - radius];
            }
            for (int i = interiorEnd; i < n; ++i)
            {
                dst[i] = sum * inv;
                sum += src[Index(i + radius + 1, n, wrap)];
                sum -= src[Index(i - radius, n, wrap)];
            }
        }

        // 垂直方向の箱型ぼかしを行走査（連続メモリアクセス）で実行し、列ストライドによるキャッシュミスを解消する。
        inline void BoxPassVertical(const float* src, float* dst, int width, int height, int radius, bool wrap)
        {
            const float inv = 1.0f / static_cast<float>(radius * 2 + 1);
            const int tileWidth = 128;
            const int tileCount = (width + tileWidth - 1) / tileWidth;
            ParallelRows(tileCount, [&](int tileIndex) {
                const int xStart = tileIndex * tileWidth;
                const int xEnd = (std::min)(width, xStart + tileWidth);
                const int span = xEnd - xStart;
                std::vector<float> columnSums(static_cast<size_t>(span), 0.0f);
                for (int k = -radius; k <= radius; ++k)
                {
                    const float* row = src + static_cast<size_t>(Index(k, height, wrap)) * width + xStart;
                    for (int localX = 0; localX < span; ++localX)
                    {
                        columnSums[localX] += row[localX];
                    }
                }
                for (int y = 0; y < height; ++y)
                {
                    float* outRow = dst + static_cast<size_t>(y) * width + xStart;
                    const float* addRow = src + static_cast<size_t>(Index(y + radius + 1, height, wrap)) * width + xStart;
                    const float* subRow = src + static_cast<size_t>(Index(y - radius, height, wrap)) * width + xStart;
                    for (int localX = 0; localX < span; ++localX)
                    {
                        outRow[localX] = columnSums[localX] * inv;
                        columnSums[localX] += addRow[localX] - subRow[localX];
                    }
                }
            });
        }

        // 3 回の箱型ぼかしでガウスぼかしを近似する。sigma はピクセル単位。
        inline void GaussianBlur(std::vector<float>& h, int width, int height, float sigma, bool wrap)
        {
            if (sigma < 0.5f || width <= 0 || height <= 0)
            {
                return;
            }
            // n 回の幅 w の箱: 分散 = n (w^2 - 1) / 12。n = 3 → w = sqrt(4σ^2 + 1)。
            const float boxWidth = std::sqrt(4.0f * sigma * sigma + 1.0f);
            const int radius = (std::max)(1, static_cast<int>(std::lround((boxWidth - 1.0f) * 0.5f)));
            const int radiusX = (std::min)(radius, width);
            const int radiusY = (std::min)(radius, height);
            std::vector<float> temp(h.size());
            for (int pass = 0; pass < 3; ++pass)
            {
                ParallelRows(height, [&](int y) {
                    const size_t row = static_cast<size_t>(y) * width;
                    BoxLineHorizontal(h.data() + row, temp.data() + row, width, radiusX, wrap);
                });
                BoxPassVertical(temp.data(), h.data(), width, height, radiusY, wrap);
            }
        }

        inline float ChannelValue(const Float4& p, HeightChannel channel, bool srgbEncoded)
        {
            const auto enc = [&](float v) {
                return srgbEncoded ? LinearToSrgb(v) : v;
            };
            switch (channel)
            {
                case HeightChannel::Average:
                    return (enc(p.X) + enc(p.Y) + enc(p.Z)) / 3.0f;
                case HeightChannel::Red:
                    return enc(p.X);
                case HeightChannel::Green:
                    return enc(p.Y);
                case HeightChannel::Blue:
                    return enc(p.Z);
                case HeightChannel::Alpha:
                    return p.W;
                case HeightChannel::Max:
                    return (std::max)({enc(p.X), enc(p.Y), enc(p.Z)});
                case HeightChannel::Luminance:
                default:
                    // 線形空間で輝度を求めてから格納値の空間へ戻す。
                    return enc(0.2126f * p.X + 0.7152f * p.Y + 0.0722f * p.Z);
            }
        }
    } // namespace ImageMapDetail

    inline const char* HeightChannelName(HeightChannel channel)
    {
        static const char* names[] = {"輝度", "RGB 平均", "R", "G", "B", "A (アルファ)", "RGB 最大"};
        return names[std::clamp(static_cast<int>(channel), 0, static_cast<int>(HeightChannel::Count) - 1)];
    }

    // 面積平均で縮小する（長辺を maxSide 以下に）。縮小不要ならそのまま複製。
    inline Image DownsampleImage(const Image& source, int maxSide)
    {
        if (source.Width <= 0 || source.Height <= 0)
        {
            return {};
        }
        const int longest = (std::max)(source.Width, source.Height);
        if (longest <= maxSide)
        {
            return source;
        }
        const double scale = static_cast<double>(maxSide) / longest;
        Image result;
        result.Width = (std::max)(1, static_cast<int>(std::lround(source.Width * scale)));
        result.Height = (std::max)(1, static_cast<int>(std::lround(source.Height * scale)));
        result.Pixels.resize(static_cast<size_t>(result.Width) * result.Height);
        ImageMapDetail::ParallelRows(result.Height, [&](int y) {
            const int y0 = static_cast<int>(static_cast<int64_t>(y) * source.Height / result.Height);
            const int y1 = (std::max)(y0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * source.Height / result.Height));
            for (int x = 0; x < result.Width; ++x)
            {
                const int x0 = static_cast<int>(static_cast<int64_t>(x) * source.Width / result.Width);
                const int x1 =
                    (std::max)(x0 + 1, static_cast<int>(static_cast<int64_t>(x + 1) * source.Width / result.Width));
                Float4 sum{0, 0, 0, 0};
                for (int sy = y0; sy < y1; ++sy)
                {
                    const Float4* row = source.Pixels.data() + static_cast<size_t>(sy) * source.Width;
                    for (int sx = x0; sx < x1; ++sx)
                    {
                        sum.X += row[sx].X;
                        sum.Y += row[sx].Y;
                        sum.Z += row[sx].Z;
                        sum.W += row[sx].W;
                    }
                }
                const float inv = 1.0f / static_cast<float>((y1 - y0) * (x1 - x0));
                result.Pixels[static_cast<size_t>(y) * result.Width + x] = {sum.X * inv, sum.Y * inv, sum.Z * inv,
                                                                            sum.W * inv};
            }
        });
        return result;
    }

    // pixelScale = 処理する画像の幅 / 元画像の幅。縮小プレビューでも書き出しと同じ見た目になるよう、
    // ぼかし半径と法線の傾きをこの比率で補正する。
    inline std::vector<float> ComputeHeight(const Image& source, const ImageMapParams& p, bool srgbEncoded,
                                            float pixelScale)
    {
        using namespace ImageMapDetail;
        const int width = source.Width;
        const int height = source.Height;
        std::vector<float> h(static_cast<size_t>(width) * height);
        ParallelRows(height, [&](int y) {
            for (int x = 0; x < width; ++x)
            {
                const size_t i = static_cast<size_t>(y) * width + x;
                const float v = std::clamp(ChannelValue(source.Pixels[i], p.Channel, srgbEncoded), 0.0f, 1.0f);
                h[i] = p.Invert ? 1.0f - v : v;
            }
        });
        GaussianBlur(h, width, height, p.BlurRadius * pixelScale, p.Tileable);
        if (p.HighPassRadius > 0.0f)
        {
            std::vector<float> low = h;
            GaussianBlur(low, width, height, p.HighPassRadius * pixelScale, p.Tileable);
            ParallelRows(height, [&](int y) {
                float* rowH = h.data() + static_cast<size_t>(y) * width;
                const float* rowLow = low.data() + static_cast<size_t>(y) * width;
                for (int x = 0; x < width; ++x)
                {
                    rowH[x] = rowH[x] - rowLow[x] + 0.5f;
                }
            });
        }
        float lo = 0.0f;
        float hi = 1.0f;
        if (p.AutoLevels && !h.empty())
        {
            const auto [mn, mx] = std::minmax_element(h.begin(), h.end());
            if (*mx - *mn > 1e-6f)
            {
                lo = *mn;
                hi = *mx;
            }
        }
        const float range = 1.0f / (hi - lo);
        const float gamma = (std::max)(p.Gamma, 0.01f);
        const bool applyGamma = gamma != 1.0f;
        ParallelRows(height, [&](int y) {
            float* rowH = h.data() + static_cast<size_t>(y) * width;
            for (int x = 0; x < width; ++x)
            {
                float t = (rowH[x] - lo) * range;
                t = std::clamp((t - 0.5f) * p.Contrast + 0.5f + p.Bias, 0.0f, 1.0f);
                if (applyGamma)
                {
                    rowH[x] = std::pow(t, gamma);
                }
                else
                {
                    rowH[x] = t;
                }
            }
        });
        return h;
    }

    inline Image HeightToNormal(const std::vector<float>& h, int width, int height, const ImageMapParams& p,
                                float pixelScale)
    {
        using namespace ImageMapDetail;
        Image out;
        out.Width = width;
        out.Height = height;
        out.Pixels.resize(h.size());
        // 縮小画像では隣接画素の差が 1/pixelScale 倍に大きくなるため、pixelScale を掛けて打ち消す。
        const float strength = p.NormalStrength * pixelScale;
        const bool isCentral = p.Filter == NormalFilter::CentralDifference;
        float side = 3.0f;
        float center = 10.0f;
        if (p.Filter == NormalFilter::Sobel)
        {
            side = 1.0f;
            center = 2.0f;
        }
        const float norm = 1.0f / (side * 2.0f + center);
        const int lastX = width - 1;
        ParallelRows(height, [&](int y) {
            const float* rowPrev = h.data() + static_cast<size_t>(Index(y - 1, height, p.Tileable)) * width;
            const float* rowCurr = h.data() + static_cast<size_t>(y) * width;
            const float* rowNext = h.data() + static_cast<size_t>(Index(y + 1, height, p.Tileable)) * width;
            Float4* rowOut = out.Pixels.data() + static_cast<size_t>(y) * width;
            for (int x = 0; x < width; ++x)
            {
                int xPrev = x - 1;
                int xNext = x + 1;
                if (x == 0)
                {
                    xPrev = Index(-1, width, p.Tileable);
                }
                if (x == lastX)
                {
                    xNext = Index(width, width, p.Tileable);
                }
                float dx = 0.0f;
                float dy = 0.0f;
                if (isCentral)
                {
                    dx = rowCurr[xNext] - rowCurr[xPrev];
                    dy = rowNext[x] - rowPrev[x];
                }
                else
                {
                    // 中央差分と同じスケールになるよう重みの合計で割る。
                    dx = ((rowPrev[xNext] - rowPrev[xPrev]) * side + (rowCurr[xNext] - rowCurr[xPrev]) * center +
                          (rowNext[xNext] - rowNext[xPrev]) * side) *
                         norm;
                    dy = ((rowNext[xPrev] - rowPrev[xPrev]) * side + (rowNext[x] - rowPrev[x]) * center +
                          (rowNext[xNext] - rowPrev[xNext]) * side) *
                         norm;
                }
                dx *= strength;
                dy *= strength;
                // プロシージャルの法線出力（GenerateTexture）と同じ (-dx, dy, 1)。FlipY で DirectX 規約。
                float nx = -dx;
                float ny = dy;
                if (p.FlipY)
                {
                    ny = -dy;
                }
                float nz = 1.0f;
                const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz);
                nx *= inv;
                ny *= inv;
                nz *= inv;
                rowOut[x] = {nx * 0.5f + 0.5f, ny * 0.5f + 0.5f, nz * 0.5f + 0.5f, 1.0f};
            }
        });
        return out;
    }

    inline ImageMaps BuildImageMaps(const Image& source, const ImageMapParams& p, bool srgbEncoded, float pixelScale)
    {
        ImageMaps maps;
        if (source.Width <= 0 || source.Height <= 0)
        {
            return maps;
        }
        const auto h = ComputeHeight(source, p, srgbEncoded, pixelScale);
        maps.Height.Width = source.Width;
        maps.Height.Height = source.Height;
        maps.Height.Pixels.resize(h.size());
        ImageMapDetail::ParallelRows(source.Height, [&](int y) {
            const float* rowH = h.data() + static_cast<size_t>(y) * source.Width;
            Float4* rowOut = maps.Height.Pixels.data() + static_cast<size_t>(y) * source.Width;
            for (int x = 0; x < source.Width; ++x)
            {
                const float heightValue = rowH[x];
                rowOut[x] = {heightValue, heightValue, heightValue, 1.0f};
            }
        });
        maps.Normal = HeightToNormal(h, source.Width, source.Height, p, pixelScale);
        return maps;
    }
} // namespace ProcStudio
