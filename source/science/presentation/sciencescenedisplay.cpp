#include "pch.h"
#include "sciencescenedisplay.h"

#include "componentmanager.h"
#include "texturemanager.h"
#include "science/core/scienceengine.h"
#include "science/core/unitsystem.h"
#include "science/optics/geometricoptics.h"
#include "science/optics/spectral.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <deque>
#include <future>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace Science
{
    namespace
    {
        constexpr const char* TextureFolder = "asset/texture/Science/";
        constexpr double ScanIntervalSeconds = 1.0;    // シーンのマテリアルを調べ直す間隔
        constexpr int FieldResolution = 128;
        constexpr int SolidResolution = 16;

        // ---- 画像 ------------------------------------------------------------------------------

        // 線形 RGB の画像。(0, 0) は見る人から見て左上（プレーンでは奥・左）。
        struct Image
        {
            int Width = 0;
            int Height = 0;
            std::vector<Rgb> Pixels;

            Image(int width, int height, const Rgb& fill = {0.0, 0.0, 0.0})
                : Width(width), Height(height), Pixels(static_cast<size_t>(width) * height, fill)
            {
            }
            Rgb& At(int x, int y)
            {
                return Pixels[static_cast<size_t>(y) * Width + x];
            }
            void Blend(int x, int y, const Rgb& color, double alpha)
            {
                if (x < 0 || y < 0 || x >= Width || y >= Height)
                {
                    return;
                }
                Rgb& pixel = At(x, y);
                for (int c = 0; c < 3; ++c)
                {
                    pixel[c] += alpha * (color[c] - pixel[c]);
                }
            }
            void Disc(double cx, double cy, double radius, const Rgb& color)
            {
                const int r = static_cast<int>(std::ceil(radius));
                for (int y = static_cast<int>(cy) - r; y <= static_cast<int>(cy) + r; ++y)
                {
                    for (int x = static_cast<int>(cx) - r; x <= static_cast<int>(cx) + r; ++x)
                    {
                        const double d = std::hypot(x + 0.5 - cx, y + 0.5 - cy);
                        Blend(x, y, color, std::clamp(radius + 0.5 - d, 0.0, 1.0));
                    }
                }
            }
        };

        double EncodeSrgb(double value)
        {
            value = std::clamp(value, 0.0, 1.0);
            return value <= 0.0031308 ? 12.92 * value : 1.055 * std::pow(value, 1.0 / 2.4) - 0.055;
        }

        uint8_t EncodeSrgb8Exact(double value)
        {
            return static_cast<uint8_t>(std::lround(EncodeSrgb(value) * 255.0));
        }

        // 線形の値 → 8 bit の sRGB。画素ごとの pow をやめ、表引きにする。
        //  ・各段階の境目（線形の値）は EncodeSrgb8Exact そのものを二分法で解いて求める
        //  ・[0, 1) を等分した区間ごとに、区間の下端での段階を持つ
        //  ・値の段階は「区間の下端の段階」から、越えた境目の分だけ進めて求める（1 区間で越える境目は高々 1 つ）
        // 境目を正確に比べるので、結果は pow で求めた値と同じになる。
        class SrgbEncoder
        {
        public:
            SrgbEncoder()
            {
                for (int level = 1; level <= 255; ++level)
                {
                    m_Thresholds[level - 1] = LowestValueReaching(level);
                }
                for (int bucket = 0; bucket < BucketCount; ++bucket)
                {
                    const double lowerEdge = static_cast<double>(bucket) / BucketCount;
                    m_BucketLevel[bucket] = LevelBySearch(lowerEdge);
                }
            }

            uint8_t Encode(double linear) const
            {
                // NaN は比較がすべて偽になるので先に除く（従来の pow 経由でも 0 になっていた）
                if (std::isnan(linear) || linear <= 0.0)
                {
                    return 0;
                }
                if (linear >= 1.0)
                {
                    return 255;
                }
                // BucketCount は 2 の累乗なので linear * BucketCount は丸め誤差なく求まり、区間の下端 <= linear が保証される
                const int bucket = static_cast<int>(linear * BucketCount);
                int level = m_BucketLevel[bucket];
                while (level < 255 && linear >= m_Thresholds[level])
                {
                    ++level;
                }
                return static_cast<uint8_t>(level);
            }

        private:
            // EncodeSrgb8Exact(value) >= level となる最小の値（EncodeSrgb は単調増加）
            static double LowestValueReaching(int level)
            {
                double below = 0.0; // 常に level 未満
                double reached = 1.0; // 常に level 以上
                while (true)
                {
                    const double middle = below + (reached - below) * 0.5;
                    const bool converged = middle <= below || middle >= reached;
                    if (converged)
                    {
                        return reached;
                    }
                    if (EncodeSrgb8Exact(middle) >= level)
                    {
                        reached = middle;
                    }
                    else
                    {
                        below = middle;
                    }
                }
            }

            // linear 以下の境目の数が 8 bit の値になる
            uint8_t LevelBySearch(double linear) const
            {
                const auto passed = std::upper_bound(m_Thresholds.begin(), m_Thresholds.end(), linear);
                return static_cast<uint8_t>(passed - m_Thresholds.begin());
            }

            static constexpr int BucketCount = 4096;
            std::array<double, 255> m_Thresholds{}; // m_Thresholds[i]：段階 i + 1 に達する最小の値
            std::array<uint8_t, BucketCount> m_BucketLevel{};
        };

        const SrgbEncoder& Srgb()
        {
            static const SrgbEncoder encoder;
            return encoder;
        }

        // テクスチャへ書き込む RGBA8 の画素。プレーンの UV は +U = −X、+V = +Z なので、見る人の向き
        // （左上が奥・左）に合わせて 180° 回して詰める。立方体・球の単色テクスチャは向きに関係しない。
        std::vector<uint8_t> EncodePixels(const Image& image)
        {
            const SrgbEncoder& srgb = Srgb();
            std::vector<uint8_t> bytes(static_cast<size_t>(image.Width) * image.Height * 4);
            for (int y = 0; y < image.Height; ++y)
            {
                for (int x = 0; x < image.Width; ++x)
                {
                    const Rgb& pixel = image.Pixels[static_cast<size_t>(y) * image.Width + x];
                    const size_t target = (static_cast<size_t>(image.Height - 1 - y) * image.Width + (image.Width - 1 - x)) * 4;
                    for (int c = 0; c < 3; ++c)
                    {
                        bytes[target + c] = srgb.Encode(pixel[c]);
                    }
                    bytes[target + 3] = 255;
                }
            }
            return bytes;
        }

        void UploadPixels(const std::string& path, int width, int height, std::vector<uint8_t> bytes)
        {
            TextureManager::UpdateDynamicPixels(std::filesystem::u8path(path), width, height, 1, true, std::move(bytes));
        }

        void Upload(const std::string& path, const Image& image)
        {
            UploadPixels(path, image.Width, image.Height, EncodePixels(image));
        }

        // ---- 色の対応 --------------------------------------------------------------------------

        // 暗い青 → 緑 → 黄の単調な明るさの色（ScienceStudio の表示と同じ考え方）
        Rgb Sequential(double t)
        {
            t = std::clamp(t, 0.0, 1.0);
            return {std::clamp(-0.1 + 1.4 * t * t, 0.0, 1.0), std::clamp(0.05 + 0.85 * t, 0.0, 1.0),
                    std::clamp(0.35 + 0.5 * std::sin(Units::Pi * t) - 0.3 * t, 0.0, 1.0)};
        }

        // 負は青、正は赤、0 は白
        Rgb Diverging(double s)
        {
            s = std::clamp(s, -1.0, 1.0);
            return {s > 0.0 ? 1.0 : 1.0 + s, 1.0 - std::fabs(s), s < 0.0 ? 1.0 : 1.0 - s};
        }

        // 輝度が最大 1 になるように明るさをそろえた色（発光体の見本用）
        Rgb NormalizeBrightest(Rgb color)
        {
            const double peak = std::max({color[0], color[1], color[2], 1.0e-9});
            for (double& value : color)
            {
                value = std::max(value, 0.0) / peak;
            }
            return color;
        }

        // 物質のないセル（NaN）を塗る色
        constexpr Rgb EmptyCellColor{0.05, 0.05, 0.06};

        // FieldSlice を正方形の画像に双線形で引き伸ばす。FieldSlice は行 0 が画像の上になるよう格納されている。
        // colorOf はテンプレートで受け、画素ごとの std::function 呼び出しを避ける（インライン化させる）。
        template<class ColorOf>
        Image FieldImage(const FieldSlice& slice, const ColorOf& colorOf, double minimum, double maximum)
        {
            Image image(FieldResolution, FieldResolution);
            if (slice.Width < 2 || slice.Height < 2 || slice.Values.empty())
            {
                return image;
            }
            const double span = maximum > minimum ? maximum - minimum : 1.0;
            for (int y = 0; y < FieldResolution; ++y)
            {
                const double gy = (y + 0.5) / FieldResolution * (slice.Height - 1);
                const int y0 = std::min(static_cast<int>(gy), slice.Height - 2);
                const double fy = gy - y0;
                for (int x = 0; x < FieldResolution; ++x)
                {
                    const double gx = (x + 0.5) / FieldResolution * (slice.Width - 1);
                    const int x0 = std::min(static_cast<int>(gx), slice.Width - 2);
                    const double fx = gx - x0;
                    const double value = (1 - fy) * ((1 - fx) * slice.At(x0, y0) + fx * slice.At(x0 + 1, y0)) +
                                         fy * ((1 - fx) * slice.At(x0, y0 + 1) + fx * slice.At(x0 + 1, y0 + 1));
                    // 近くの 4 点のどれかが空セルなら NaN になるので、空セルの色にする
                    image.At(x, y) = std::isnan(value) ? EmptyCellColor : colorOf((value - minimum) / span);
                }
            }
            return image;
        }

        // 空セル（NaN）を除いた値の範囲。固定範囲があればそれを使う。
        void FiniteRange(const FieldSlice& slice, float& minimum, float& maximum)
        {
            if (slice.FixedMaximum > slice.FixedMinimum)
            {
                minimum = slice.FixedMinimum;
                maximum = slice.FixedMaximum;
                return;
            }
            minimum = std::numeric_limits<float>::max();
            maximum = std::numeric_limits<float>::lowest();
            for (float value : slice.Values)
            {
                if (!std::isnan(value))
                {
                    minimum = std::min(minimum, value);
                    maximum = std::max(maximum, value);
                }
            }
            if (minimum > maximum)
            {
                minimum = maximum = 0.0f;
            }
        }

        Image SequentialField(const FieldSlice& slice)
        {
            float minimum = 0.0f, maximum = 0.0f;
            FiniteRange(slice, minimum, maximum);
            return FieldImage(slice, Sequential, minimum, maximum);
        }

        Image SolidImage(const Rgb& color)
        {
            return Image(SolidResolution, SolidResolution, color);
        }

        // ---- 現象ごとの描画 ----------------------------------------------------------------------

        Image DrawHeat(bool liquid)
        {
            const auto& heat = ScienceEngine::Heat().Latest();
            if (heat.Revision == 0)
            {
                return Image(FieldResolution, FieldResolution);
            }
            if (liquid)
            {
                return FieldImage(heat.Liquid, [](double t) { return Rgb{0.1 + 0.1 * t, 0.15 + 0.45 * t, 0.25 + 0.75 * t}; }, 0.0, 1.0);
            }
            return SequentialField(heat.Temperature);
        }

        Image DrawFlame()
        {
            const auto& state = ScienceEngine::Chemistry().Reactor().Current();
            // 900 K 未満では目に見える熱放射はほとんどないので、暗い色にする
            const double glow = std::clamp((state.TemperatureKelvin - 900.0) / 1500.0, 0.0, 1.0);
            const Rgb color = NormalizeBrightest(Spectral::BlackbodyColor(std::max(state.TemperatureKelvin, 1000.0)));
            return SolidImage({0.04 + glow * color[0], 0.04 + glow * color[1], 0.04 + glow * color[2]});
        }

        Image DrawSteel()
        {
            const ScienceMaterialAppearance appearance = ScienceEngine::Corrosion().Steel().Appearance();
            // 錆はまだらに広がるので、被覆率に応じて決定的なまだら模様で色を混ぜる（表示用）
            Image image(64, 64);
            for (int y = 0; y < 64; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    const double mottling = 0.5 + 0.25 * std::sin(0.37 * x + 1.3 * std::sin(0.21 * y)) +
                                            0.25 * std::sin(0.29 * y + 0.9 * std::sin(0.33 * x));
                    const double shade = 0.85 + 0.3 * (mottling - 0.5) * appearance.RustCoverage;
                    for (int c = 0; c < 3; ++c)
                    {
                        image.At(x, y)[c] = appearance.BaseColor[c] * shade;
                    }
                }
            }
            return image;
        }

        Image DrawOxide(double nanometers)
        {
            ScienceMaterial silicon(ScienceMaterialKind::Silicon);
            silicon.SetOxideNanometers(nanometers);
            return SolidImage(silicon.Appearance().BaseColor);
        }

        Image DrawSoapFilm()
        {
            // 水の膜（n = 1.33）を、上（奥）0 nm → 下（手前）1200 nm のくさび形にする。
            // 反射率は最大でも 0.1 程度と暗いので、表示用に 3 倍する。
            constexpr double DisplayGain = 3.0;
            Image image(FieldResolution, FieldResolution);
            for (int y = 0; y < FieldResolution; ++y)
            {
                const double thickness = 1200.0 * (y + 0.5) / FieldResolution;
                const Rgb color = Spectral::ReflectanceColor([&](double wavelength) {
                    return Spectral::ThinFilmReflectance(wavelength, 1.0, 1.33, thickness, {1.0, 0.0});
                });
                for (int x = 0; x < FieldResolution; ++x)
                {
                    image.At(x, y) = {color[0] * DisplayGain, color[1] * DisplayGain, color[2] * DisplayGain};
                }
            }
            return image;
        }

        Image DrawSpectrum()
        {
            // 上半分：単色光の色（等色関数 → sRGB、明るさをそろえる）。下半分：5800 K の黒体の分光放射輝度の曲線。
            Image image(FieldResolution, FieldResolution, {0.02, 0.02, 0.02});
            const auto wavelengthAt = [](int x) {
                return Spectral::MinimumWavelength +
                       (Spectral::MaximumWavelength - Spectral::MinimumWavelength) * (x + 0.5) / FieldResolution;
            };
            double peak = 0.0;
            for (int x = 0; x < FieldResolution; ++x)
            {
                peak = std::max(peak, Spectral::PlanckRadiance(wavelengthAt(x), 5800.0));
            }
            for (int x = 0; x < FieldResolution; ++x)
            {
                const double wavelength = wavelengthAt(x);
                const auto cmf = Spectral::ColorMatching(wavelength);
                Rgb color = Spectral::XyzToLinearSrgb(cmf);
                const double luminance = std::clamp(cmf[1] * 1.5, 0.0, 1.0);
                color = NormalizeBrightest(color);
                for (int y = 0; y < FieldResolution / 2; ++y)
                {
                    image.At(x, y) = {color[0] * luminance, color[1] * luminance, color[2] * luminance};
                }
                const double radiance = Spectral::PlanckRadiance(wavelength, 5800.0) / peak;
                const int top = FieldResolution - 1 - static_cast<int>(radiance * (FieldResolution / 2 - 4));
                for (int y = top; y < FieldResolution; ++y)
                {
                    image.At(x, y) = {color[0] * 0.35, color[1] * 0.35, color[2] * 0.35};
                }
                image.Blend(x, top, {1.0, 1.0, 1.0}, 1.0);
            }
            return image;
        }

        Image DrawCaustics(double time)
        {
            CausticSettings settings;
            // 1 フレームの描画を数 ms に収めるため、水面の分割と光子数を抑える
            settings.SurfaceCells = 48;
            settings.PhotonsPerCell = 2;
            settings.DepthMeters = 0.6;
            const double size = settings.SurfaceCells * settings.CellMeters;
            constexpr double TwoPi = 2.0 * Units::Pi;
            const FieldSlice slice = CausticTracer::Trace(settings, [&](double x, double z) {
                return 0.003 * std::cos(TwoPi * 3.0 * x / size + 1.1 * time) +
                       0.0025 * std::sin(TwoPi * 2.0 * z / size - 0.8 * time) +
                       0.0015 * std::cos(TwoPi * (4.0 * x + 3.0 * z) / size + 1.7 * time);
            });
            // 水底の砂の色に照度を掛ける（照度 1 = 平らな水面の下）
            return FieldImage(slice, [](double t) {
                const double irradiance = t * 3.0;
                return Rgb{0.05 + 0.25 * irradiance, 0.12 + 0.3 * irradiance, 0.2 + 0.3 * irradiance};
            }, 0.0, 3.0);
        }

        Image DrawMirage()
        {
            // 横から見た図：横 1500 m、縦 0–4 m。背景は気温（地面に近いほど暖色）、白い線が目の高さ 1.6 m から出た光線。
            constexpr double Distance = 1500.0;
            constexpr double Top = 4.0;
            AtmosphereLayer air;
            air.AirKelvin = Units::CelsiusToKelvin(ScienceEngine::Atmosphere().SurfaceTemperatureCelsius);
            Image image(FieldResolution, FieldResolution);
            for (int y = 0; y < FieldResolution; ++y)
            {
                const double height = Top * (1.0 - (y + 0.5) / FieldResolution);
                const double excess = std::clamp((air.Temperature(height) - air.AirKelvin) / 15.0, 0.0, 1.0);
                for (int x = 0; x < FieldResolution; ++x)
                {
                    image.At(x, y) = {0.15 + 0.6 * excess, 0.25 + 0.15 * excess, 0.45 - 0.3 * excess};
                }
            }
            for (int ray = 0; ray < 13; ++ray)
            {
                const double elevation = (-6.0 + 8.0 * ray / 12.0) * 1.0e-3;
                for (const RayPoint& point : MirageTracer::Trace(air, 1.6, elevation, Distance, 2.0))
                {
                    const double px = point.X / Distance * FieldResolution;
                    const double py = (1.0 - point.Z / Top) * FieldResolution;
                    image.Blend(static_cast<int>(px), static_cast<int>(py), {1.0, 1.0, 1.0}, 0.9);
                }
            }
            for (int x = 0; x < FieldResolution; ++x)
            {
                image.At(x, FieldResolution - 1) = {0.2, 0.18, 0.15}; // 地面
            }
            return image;
        }

        Image DrawErosion()
        {
            const auto& terrain = ScienceEngine::Erosion().Latest();
            if (terrain.Height.Width == 0)
            {
                return Image(FieldResolution, FieldResolution);
            }
            const FieldSlice& height = terrain.Height;
            const FieldSlice& water = terrain.Water;
            float low = 0.0f, high = 0.0f;
            FiniteRange(height, low, high);
            Image image = FieldImage(height, [](double t) {
                // 低地の緑 → 斜面の茶 → 高地の白
                const Rgb lowland{0.18, 0.32, 0.12}, slope{0.42, 0.33, 0.22}, peak{0.9, 0.9, 0.88};
                Rgb color{};
                for (int c = 0; c < 3; ++c)
                {
                    color[c] = t < 0.6 ? lowland[c] + (slope[c] - lowland[c]) * t / 0.6
                                       : slope[c] + (peak[c] - slope[c]) * (t - 0.6) / 0.4;
                }
                return color;
            }, low, high);
            // 水深 5 mm 以上の場所を青く重ねる
            const Image wet = FieldImage(water, [](double t) { return Rgb{t, t, t}; }, 0.0, 0.05);
            for (size_t index = 0; index < image.Pixels.size(); ++index)
            {
                const double depth = wet.Pixels[index][0];
                for (int c = 0; c < 3; ++c)
                {
                    const double blue[3] = {0.1, 0.3, 0.8};
                    image.Pixels[index][c] += std::clamp(depth, 0.0, 0.8) * (blue[c] - image.Pixels[index][c]);
                }
            }
            return image;
        }

        Image DrawElectricField()
        {
            const auto& electric = ScienceEngine::Fields().Latest().Electric;
            if (!electric)
            {
                return Image(FieldResolution, FieldResolution, {1.0, 1.0, 1.0});
            }
            const auto& slice = *electric;
            float minimum = 0.0f, maximum = 0.0f;
            FiniteRange(slice, minimum, maximum);
            const double extent = std::max({std::fabs(minimum), std::fabs(maximum), 1.0e-12f});
            return FieldImage(slice, [](double t) { return Diverging(2.0 * t - 1.0); }, -extent, extent);
        }

        Image DrawPlasma()
        {
            // 位相空間（横：位置 x、縦：速度 v）の粒子の密度
            const auto& counts = ScienceEngine::Fields().Latest().PhaseCounts;
            constexpr int resolution = FieldSimulation::PhaseResolution;
            Image image(resolution, resolution, {0.02, 0.02, 0.05});
            if (counts.empty())
            {
                return image;
            }
            for (size_t index = 0; index < counts.size(); ++index)
            {
                const double t = std::min(1.0, counts[index] / 12.0);
                image.Pixels[index] = {0.02 + 0.5 * t, 0.02 + 0.9 * t, 0.05 + 0.95 * t};
            }
            return image;
        }

        Image DrawOrbits(std::vector<std::deque<std::array<double, 2>>>& trails)
        {
            // 上から見た内側の太陽系（火星までが収まる縮尺）。軌跡は直近の位置を残して描く。
            constexpr size_t TrailLength = 160;
            Image image(FieldResolution, FieldResolution, {0.01, 0.01, 0.03});
            const auto& bodies = ScienceEngine::AstroBio().Latest().Bodies;
            if (bodies.empty())
            {
                return image;
            }
            trails.resize(bodies.size());
            const double scale = FieldResolution * 0.5 / (1.7 * GravitySystem::AstronomicalUnit);
            const double center = FieldResolution * 0.5;
            const Rgb colors[] = {{1.0, 0.8, 0.3}, {0.7, 0.7, 0.7}, {0.95, 0.85, 0.6}, {0.3, 0.6, 1.0}, {1.0, 0.4, 0.25}, {0.9, 0.75, 0.55}};
            for (size_t index = 0; index < bodies.size(); ++index)
            {
                const double x = center + bodies[index].Position[0] * scale;
                const double y = center - bodies[index].Position[1] * scale;
                auto& trail = trails[index];
                trail.push_back({x, y});
                if (trail.size() > TrailLength)
                {
                    trail.pop_front();
                }
                const Rgb& color = colors[std::min(index, std::size(colors) - 1)];
                for (size_t point = 0; point < trail.size(); ++point)
                {
                    image.Blend(static_cast<int>(trail[point][0]), static_cast<int>(trail[point][1]), color,
                                0.6 * (point + 1) / trail.size());
                }
                image.Disc(x, y, index == 0 ? 3.5 : 1.8, color);
            }
            return image;
        }

        Image DrawColony()
        {
            const auto& colony = ScienceEngine::AstroBio().Latest();
            if (colony.TotalBiomass <= 0.0)
            {
                return Image(FieldResolution, FieldResolution, {0.85, 0.8, 0.6});
            }
            float minimum = 0.0f, maximum = 0.0f;
            const FieldSlice& slice = colony.Biomass;
            FiniteRange(slice, minimum, maximum);
            // 寒天培地（淡い黄）の上のコロニー（白〜クリーム色）
            return FieldImage(slice, [](double t) {
                return Rgb{0.85 - 0.45 * t * (1 - t) + 0.1 * t, 0.8 + 0.12 * t, 0.6 + 0.3 * t};
            }, 0.0, std::max(maximum, 0.1f));
        }

        // ---- 現象の一覧 ----------------------------------------------------------------------------

        enum class Sample
        {
            HeatTemperature,
            HeatLiquid,
            GrayScott,
            Flame,
            Steel,
            SiliconLive,
            Oxide50,
            Oxide100,
            Oxide200,
            Oxide300,
            Oxide500,
            Blackbody1500,
            Blackbody3000,
            Blackbody5800,
            Blackbody10000,
            SoapFilm,
            Spectrum,
            Caustics,
            Mirage,
            Erosion,
            ElectricField,
            Plasma,
            Orbits,
            Colony,
        };

        struct SampleInfo
        {
            Sample Id;
            const char* File;
            bool Animated; // false なら初めて見つけたときに 1 回だけ描く
        };

        constexpr SampleInfo kSamples[] = {
            {Sample::HeatTemperature, "heat_temperature.png", true},
            {Sample::HeatLiquid, "heat_liquid.png", true},
            {Sample::GrayScott, "gray_scott.png", true},
            {Sample::Flame, "flame.png", true},
            {Sample::Steel, "steel_rust.png", true},
            {Sample::SiliconLive, "silicon_furnace.png", true},
            {Sample::Oxide50, "oxide_050nm.png", false},
            {Sample::Oxide100, "oxide_100nm.png", false},
            {Sample::Oxide200, "oxide_200nm.png", false},
            {Sample::Oxide300, "oxide_300nm.png", false},
            {Sample::Oxide500, "oxide_500nm.png", false},
            {Sample::Blackbody1500, "blackbody_1500K.png", false},
            {Sample::Blackbody3000, "blackbody_3000K.png", false},
            {Sample::Blackbody5800, "blackbody_5800K.png", false},
            {Sample::Blackbody10000, "blackbody_10000K.png", false},
            {Sample::SoapFilm, "soap_film.png", false},
            {Sample::Spectrum, "spectrum.png", false},
            {Sample::Caustics, "caustics.png", true},
            {Sample::Mirage, "mirage.png", true},
            {Sample::Erosion, "erosion.png", true},
            {Sample::ElectricField, "fdtd.png", true},
            {Sample::Plasma, "plasma.png", true},
            {Sample::Orbits, "orbits.png", true},
            {Sample::Colony, "colony.png", true},
        };

        struct DisplayState
        {
            double SinceScan = ScanIntervalSeconds; // 最初の更新ですぐに調べる
            double Time = 0.0;
            double FlameDoneSeconds = 0.0;
            size_t NextSample = 0;                         // 次に描き直す kSamples の位置（1 フレームに 1 つずつ回る）
            std::unordered_map<int, int> Present;          // シーンが使っている現象と SRV
            std::unordered_set<int> Activated;             // ソルバーを有効にした現象
            std::unordered_map<int, Image> StaticImages;   // 一度描いた静的な現象の画像
            std::unordered_map<int, uint64_t> UploadedRevision;
            std::vector<std::deque<std::array<double, 2>>> Trails;
            // 水面の集光は光線追跡が重いので、主スレッドを止めないよう計算スレッドで RGBA8 まで作る
            std::future<std::vector<uint8_t>> CausticsPixels;
        };

        DisplayState& State()
        {
            static DisplayState state;
            return state;
        }

        bool SamePathCharacters(std::string_view input, std::string_view expected)
        {
            return std::equal(input.begin(), input.end(), expected.begin(), expected.end(),
                              [](unsigned char a, unsigned char b) {
                if (a == '\\')
                {
                    a = '/';
                }
                return std::tolower(a) == std::tolower(b);
            });
        }

        // シーンのマテリアルが使っている Science テクスチャを集める
        std::unordered_map<int, int> ScanScene()
        {
            std::unordered_map<int, int> present;
            const std::string_view folder = TextureFolder;
            ComponentManager::ForEachComponent<MaterialComponent>([&](EntityID, MaterialComponent& material) {
                const std::string_view path = material.TexturePath;
                if (path.size() <= folder.size() || !SamePathCharacters(path.substr(0, folder.size()), folder))
                {
                    return;
                }
                for (const SampleInfo& sample : kSamples)
                {
                    if (SamePathCharacters(path.substr(folder.size()), sample.File))
                    {
                        const int id = static_cast<int>(sample.Id);
                        auto [entry, inserted] = present.try_emplace(id, material.TextureID);
                        if (!inserted && entry->second < 0)
                        {
                            entry->second = material.TextureID;
                        }
                        break;
                    }
                }
            });
            for (const SampleInfo& sample : kSamples)
            {
                const auto entry = present.find(static_cast<int>(sample.Id));
                if (entry != present.end() && entry->second < 0)
                {
                    entry->second = TextureManager::FindLoadedTexture(std::filesystem::u8path(
                        std::string(TextureFolder) + sample.File));
                }
            }
            return present;
        }

        std::optional<uint64_t> DisplayRevision(const SampleInfo& sample)
        {
            if (!sample.Animated)
            {
                return 0;
            }
            switch (sample.Id)
            {
                case Sample::HeatTemperature:
                case Sample::HeatLiquid:
                    return ScienceEngine::Heat().Latest().Revision;
                case Sample::GrayScott:
                case Sample::Flame:
                    return ScienceEngine::Chemistry().Revision();
                case Sample::Steel:
                case Sample::SiliconLive:
                    return ScienceEngine::Corrosion().Revision();
                case Sample::Mirage:
                    // 蜃気楼の図は地表の気温だけで決まる。気温のビット列を版として使い、変わったときだけ描き直す。
                    return std::bit_cast<uint32_t>(ScienceEngine::Atmosphere().SurfaceTemperatureCelsius);
                case Sample::Erosion:
                    return ScienceEngine::Erosion().Latest().Revision;
                case Sample::ElectricField:
                case Sample::Plasma:
                    return ScienceEngine::Fields().Latest().Revision;
                case Sample::Orbits:
                case Sample::Colony:
                    return ScienceEngine::AstroBio().Latest().Revision;
                default:
                    return std::nullopt;
            }
        }

        // シーンに初めて現れた現象のソルバーを動かす（以後は ScienceStudio の設定どおり）
        void Activate(Sample sample)
        {
            auto& chemistry = ScienceEngine::ChemistryScene();
            auto& lab = ScienceEngine::Laboratory();
            switch (sample)
            {
            case Sample::HeatTemperature:
            case Sample::HeatLiquid:
                ScienceEngine::HeatScene().Enabled = true;
                break;
            case Sample::GrayScott:
                chemistry.ReactionDiffusionEnabled = true;
                break;
            case Sample::Flame:
                chemistry.CombustionEnabled = true;
                break;
            case Sample::Steel:
            case Sample::SiliconLive:
                chemistry.CorrosionEnabled = true;
                break;
            case Sample::Erosion:
                lab.ErosionEnabled = true;
                break;
            case Sample::ElectricField:
                lab.ElectromagneticEnabled = true;
                break;
            case Sample::Plasma:
                lab.PlasmaEnabled = true;
                break;
            case Sample::Orbits:
                lab.GravityEnabled = true;
                break;
            case Sample::Colony:
                lab.GrowthEnabled = true;
                break;
            default:
                break; // 静的な見本はソルバーを使わない
            }
        }

        Image Draw(Sample sample, DisplayState& state)
        {
            switch (sample)
            {
            case Sample::HeatTemperature:
                return DrawHeat(false);
            case Sample::HeatLiquid:
                return DrawHeat(true);
            case Sample::GrayScott:
                return SequentialField(ScienceEngine::Chemistry().PatternSlice());
            case Sample::Flame:
                return DrawFlame();
            case Sample::Steel:
                return DrawSteel();
            case Sample::SiliconLive:
                return SolidImage(ScienceEngine::Corrosion().Silicon().Appearance().BaseColor);
            case Sample::Oxide50:
                return DrawOxide(50.0);
            case Sample::Oxide100:
                return DrawOxide(100.0);
            case Sample::Oxide200:
                return DrawOxide(200.0);
            case Sample::Oxide300:
                return DrawOxide(300.0);
            case Sample::Oxide500:
                return DrawOxide(500.0);
            case Sample::Blackbody1500:
                return SolidImage(NormalizeBrightest(Spectral::BlackbodyColor(1500.0)));
            case Sample::Blackbody3000:
                return SolidImage(NormalizeBrightest(Spectral::BlackbodyColor(3000.0)));
            case Sample::Blackbody5800:
                return SolidImage(NormalizeBrightest(Spectral::BlackbodyColor(5800.0)));
            case Sample::Blackbody10000:
                return SolidImage(NormalizeBrightest(Spectral::BlackbodyColor(10000.0)));
            case Sample::SoapFilm:
                return DrawSoapFilm();
            case Sample::Spectrum:
                return DrawSpectrum();
            case Sample::Caustics:
                return DrawCaustics(state.Time);
            case Sample::Mirage:
                return DrawMirage();
            case Sample::Erosion:
                return DrawErosion();
            case Sample::ElectricField:
                return DrawElectricField();
            case Sample::Plasma:
                return DrawPlasma();
            case Sample::Orbits:
                return DrawOrbits(state.Trails);
            case Sample::Colony:
                return DrawColony();
            }
            return SolidImage({1.0, 0.0, 1.0});
        }

        // 燃え尽きた反応器を数秒後に初期状態へ戻し、着火から燃焼までを繰り返し見せる
        // 前回の計算が終わっていればその画素を書き込み、次の時刻の計算を始める。書き込んだら true。
        // DrawCaustics は時刻だけで決まる純粋な計算で、ソルバーの状態に触れないので別スレッドで描いてよい。
        bool PublishCaustics(DisplayState& state, const std::string& path)
        {
            auto& job = state.CausticsPixels;
            if (job.valid() && job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                return false;
            }
            bool uploaded = false;
            if (job.valid())
            {
                UploadPixels(path, FieldResolution, FieldResolution, job.get());
                uploaded = true;
            }
            const double time = state.Time;
            job = std::async(std::launch::async, [time] {
                return EncodePixels(DrawCaustics(time));
            });
            return uploaded;
        }

        void LoopCombustion(DisplayState& state, double wallSeconds)
        {
            const CombustionReactor& reactor = ScienceEngine::Chemistry().Reactor();
            const bool finished = reactor.MaxProgress() > 0.0 && reactor.Current().Progress >= 0.999 * reactor.MaxProgress();
            state.FlameDoneSeconds = finished ? state.FlameDoneSeconds + wallSeconds : 0.0;
            if (state.FlameDoneSeconds > 4.0)
            {
                ScienceEngine::Chemistry().RequestReset();
                state.FlameDoneSeconds = 0.0;
            }
        }
    }

    void ScienceSceneDisplay::Update(double wallSeconds)
    {
        if (!std::isfinite(wallSeconds) || wallSeconds <= 0.0)
        {
            return;
        }
        DisplayState& state = State();
        state.Time += wallSeconds;
        state.SinceScan += wallSeconds;
        if (state.SinceScan >= ScanIntervalSeconds)
        {
            state.SinceScan = 0.0;
            state.Present = ScanScene();
            for (const SampleInfo& sample : kSamples)
            {
                const int id = static_cast<int>(sample.Id);
                if (!state.Present.count(id))
                {
                    continue;
                }
                if (state.Activated.insert(id).second)
                {
                    Activate(sample.Id);
                }
            }
        }
        if (state.Present.count(static_cast<int>(Sample::Flame)))
        {
            LoopCombustion(state, wallSeconds);
        }
        // Publish at most one texture per frame, including static previews after a scene load.
        constexpr size_t SampleCount = std::size(kSamples);
        for (size_t tried = 0; tried < SampleCount; ++tried)
        {
            const SampleInfo& sample = kSamples[state.NextSample];
            state.NextSample = (state.NextSample + 1) % SampleCount;
            const int id = static_cast<int>(sample.Id);
            const auto visible = state.Present.find(id);
            if (visible == state.Present.end() || visible->second < 0)
            {
                continue;
            }
            const auto revision = DisplayRevision(sample);
            if (revision)
            {
                uint64_t textureRevision = 0;
                TextureManager::GetTextureResource(visible->second, nullptr, &textureRevision);
                const auto last = state.UploadedRevision.find(id);
                if (textureRevision != 0 && last != state.UploadedRevision.end() && last->second == *revision)
                {
                    continue;
                }
                state.UploadedRevision.insert_or_assign(id, *revision);
            }
            const auto path = std::string(TextureFolder) + sample.File;
            if (sample.Id == Sample::Caustics)
            {
                // 計算中なら、このフレームの書き込みは次の現象に譲る
                if (PublishCaustics(state, path))
                {
                    break;
                }
                continue;
            }
            if (sample.Animated)
            {
                Upload(path, Draw(sample.Id, state));
            }
            else
            {
                auto cached = state.StaticImages.find(id);
                if (cached == state.StaticImages.end())
                {
                    cached = state.StaticImages.emplace(id, Draw(sample.Id, state)).first;
                }
                Upload(path, cached->second);
            }
            break;
        }
    }
}
