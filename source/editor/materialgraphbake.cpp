#include "pch.h"
#include "materialgraphbake.h"
#include <bit>
#include "materialgraphtextures.h"
#include "proceduralio.h"
#include "materialmanager.h"
#include "texturemanager.h"
#include "world.h"
#include <algorithm>
#include <future>
#include <fstream>
#include <mutex>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <memory>
#include <thread>
#ifdef _WIN32
#include <objbase.h>
#endif

namespace MaterialGraphBake
{
    namespace
    {
        using Kind = MaterialNodeKind;
        using Pin = MaterialOutputPin;
        using MaterialGraphEval::Context;
        using MaterialGraphEval::Evaluator;
        using MaterialGraphEval::Value;

        size_t PinIndex(Pin pin)
        {
            return static_cast<size_t>(pin);
        }

        uint32_t Bit(MaterialTextureSlot slot)
        {
            return 1u << static_cast<uint32_t>(slot);
        }

        float Saturate(float v)
        {
            return std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
        }

        Value Expand(Value value, int count)
        {
            if (value.N == 1)
            {
                value.V[1] = value.V[2] = value.V[0];
                value.V[3] = 1.0f;
            }
            else if (value.N < 4)
            {
                value.V[3] = 1.0f;
            }
            value.N = count;
            return value;
        }

        const MaterialGraphNode* FindOutputNode(const MaterialGraph& graph)
        {
            for (const auto& node : graph.Nodes)
            {
                if (node.Kind == Kind::Output)
                {
                    return &node;
                }
            }
            return nullptr;
        }

        // UV 平面のピクセル (x, y) を評価するときの入力（ベイクと同じ：正面から見た平面）
        Context PixelContext(int x, int y, int resolution, float time)
        {
            Context context;
            context.UV[0] = (x + 0.5f) / resolution;
            context.UV[1] = (y + 0.5f) / resolution;
            context.Position[0] = context.UV[0] * 2.0f - 1.0f;
            context.Position[1] = 1.0f - context.UV[1] * 2.0f;
            context.Position[2] = 0.0f;
            context.Normal[0] = context.Normal[1] = 0.0f;
            context.Normal[2] = -1.0f;
            context.Camera[0] = context.Camera[1] = 0.0f;
            context.Camera[2] = -1.0f;
            context.Time = time;
            context.PixelSize = 1.0f / resolution;
            return context;
        }
    } // namespace

    const char* SlotName(MaterialTextureSlot slot)
    {
        switch (slot)
        {
            case MaterialTextureSlot::BaseColor:
                return "BaseColor";
            case MaterialTextureSlot::Normal:
                return "Normal";
            case MaterialTextureSlot::MetallicRoughness:
                return "MetallicRoughness";
            case MaterialTextureSlot::AO:
                return "AO";
            case MaterialTextureSlot::Emissive:
                return "Emissive";
            case MaterialTextureSlot::Height:
                return "Height";
            default:
                return "Unknown";
        }
    }

    bool Evaluate(const Request& request, const MaterialGraphEval::TextureSampler& sampler, Images& images,
                  std::string& error)
    {
        const MaterialGraph& graph = request.Graph;
        const MaterialGraphNode* output = nullptr;
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == Kind::Output)
            {
                output = &node;
                break;
            }
        }
        if (!output || output->InputPins.size() < PinIndex(Pin::Count))
        {
            error = "Material Output ノードがありません。";
            return false;
        }
        if (!graph.Validate(error))
        {
            return false;
        }
        const int resolution = std::clamp(request.Resolution, 16, 4096);
        images.Resolution = resolution;
        images.Mask = request.Mask;
        images.EmissivePeak = 1.0f;
        const size_t pixelCount = static_cast<size_t>(resolution) * resolution;
        for (size_t slot = 0; slot < kSlotCount; ++slot)
        {
            images.Pixels[slot].clear();
            if (request.Mask & (1u << slot))
            {
                images.Pixels[slot].assign(pixelCount, {0.0f, 0.0f, 0.0f, 1.0f});
            }
        }
        if (request.Mask == 0)
        {
            return true;
        }

        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(graph, topology);
        // 旧グラフの「Color サンプラーの法線マップ」は格納値に戻してから使う（プレビューと同じ）
        const auto* normalSource = MaterialGraphEval::ResolveSource(graph, *output, PinIndex(Pin::Normal));
        const bool legacyColorNormal = normalSource && normalSource->SplitPins.empty() &&
                                       normalSource->Kind == Kind::TextureSample &&
                                       static_cast<int>(normalSource->Value[0]) ==
                                           static_cast<int>(MaterialSamplerType::Color);

        int threads = request.Threads;
        if (threads <= 0)
        {
            threads = (std::max)(1, static_cast<int>(std::thread::hardware_concurrency()) / 2);
        }
        threads = std::clamp(threads, 1, 32);
        threads = (std::min)(threads, resolution);
        std::atomic<int> nextRow{0};
        std::vector<float> peaks(static_cast<size_t>(threads), 0.0f);

        const auto worker = [&](int index) {
            Evaluator evaluator(graph, topology, sampler);
            float peak = 0.0f;
            for (int y = nextRow.fetch_add(1); y < resolution; y = nextRow.fetch_add(1))
            {
                if (MaterialGraphGpu::IsCancelled())
                {
                    break; // アプリ終了中：残りの行は評価しない（終了処理を待たせない）
                }
                for (int x = 0; x < resolution; ++x)
                {
                    Context context;
                    context.UV[0] = (x + 0.5f) / resolution;
                    context.UV[1] = (y + 0.5f) / resolution;
                    context.Position[0] = context.UV[0] * 2.0f - 1.0f;
                    context.Position[1] = 1.0f - context.UV[1] * 2.0f;
                    context.Position[2] = 0.0f;
                    context.Normal[0] = context.Normal[1] = 0.0f;
                    context.Normal[2] = -1.0f;
                    context.Camera[0] = context.Camera[1] = 0.0f;
                    context.Camera[2] = -1.0f; // 正面から見た値（視線依存の式）
                    context.Time = request.Time;
                    context.PixelSize = 1.0f / resolution;
                    evaluator.Reset(context);
                    const size_t pixel = static_cast<size_t>(y) * resolution + x;
                    const auto in = [&](Pin pin) {
                        return evaluator.Input(*output, PinIndex(pin), 0);
                    };
                    if (request.Mask & Bit(MaterialTextureSlot::BaseColor))
                    {
                        const Value color = Expand(in(Pin::BaseColor), 4);
                        float alpha = Saturate(color.V[3]);
                        if (request.Alpha == MaterialGraphPreview::AlphaSource::Opacity)
                        {
                            alpha *= Saturate(in(Pin::Opacity).V[0]);
                        }
                        else if (request.Alpha == MaterialGraphPreview::AlphaSource::OpacityMask)
                        {
                            alpha = Saturate(in(Pin::OpacityMask).V[0]);
                        }
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::BaseColor)][pixel] = {
                            Saturate(color.V[0]), Saturate(color.V[1]), Saturate(color.V[2]), alpha};
                    }
                    if (request.Mask & Bit(MaterialTextureSlot::Normal))
                    {
                        Value normal = MaterialGraphEval::Promote(in(Pin::Normal), 3);
                        float n[3] = {normal.V[0], normal.V[1], normal.V[2]};
                        if (legacyColorNormal)
                        {
                            for (float& c : n)
                            {
                                c = MaterialGraphEval::LinearToSrgb(c) * 2.0f - 1.0f;
                            }
                        }
                        const float length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                        if (length > 1e-6f && std::isfinite(length))
                        {
                            for (float& c : n)
                            {
                                c /= length;
                            }
                        }
                        else
                        {
                            n[0] = n[1] = 0.0f;
                            n[2] = 1.0f;
                        }
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::Normal)][pixel] = {
                            n[0] * 0.5f + 0.5f, n[1] * 0.5f + 0.5f, n[2] * 0.5f + 0.5f, 1.0f};
                    }
                    if (request.Mask & Bit(MaterialTextureSlot::MetallicRoughness))
                    {
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::MetallicRoughness)][pixel] = {
                            Saturate(in(Pin::Metallic).V[0]), Saturate(in(Pin::Roughness).V[0]), 0.0f, 1.0f};
                    }
                    if (request.Mask & Bit(MaterialTextureSlot::AO))
                    {
                        const float ao = Saturate(in(Pin::AO).V[0]);
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::AO)][pixel] = {ao, ao, ao, 1.0f};
                    }
                    if (request.Mask & Bit(MaterialTextureSlot::Emissive))
                    {
                        const Value emissive = Expand(in(Pin::Emissive), 4);
                        std::array<float, 4> value{};
                        for (int c = 0; c < 3; ++c)
                        {
                            value[c] = std::isfinite(emissive.V[c]) ? (std::max)(emissive.V[c], 0.0f) : 0.0f;
                            peak = (std::max)(peak, value[c]);
                        }
                        value[3] = 1.0f;
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::Emissive)][pixel] = value;
                    }
                    if (request.Mask & Bit(MaterialTextureSlot::Height))
                    {
                        const float h = Saturate(in(Pin::Height).V[0]);
                        images.Pixels[static_cast<size_t>(MaterialTextureSlot::Height)][pixel] = {h, h, h, 1.0f};
                    }
                }
            }
            peaks[static_cast<size_t>(index)] = peak;
        };
        std::vector<std::thread> pool;
        for (int i = 1; i < threads; ++i)
        {
            pool.emplace_back(worker, i);
        }
        worker(0);
        for (auto& thread : pool)
        {
            thread.join();
        }
        if (MaterialGraphGpu::IsCancelled())
        {
            error = "アプリの終了により評価を中止しました";
            return false;
        }
        // Emissive は最大値で正規化して保存（強度はマテリアルの EmissiveIntensity に入れる）
        // ライブ更新はベイク時の最大値（マテリアルの強度）に合わせ、明るさがフレームごとに揺れないようにする
        if (request.Mask & Bit(MaterialTextureSlot::Emissive))
        {
            const float peak = request.EmissiveScale > 0.0f
                                   ? request.EmissiveScale
                                   : (std::min)(*std::max_element(peaks.begin(), peaks.end()), 65504.0f);
            images.EmissivePeak = peak;
            auto& pixels = images.Pixels[static_cast<size_t>(MaterialTextureSlot::Emissive)];
            for (auto& value : pixels)
            {
                for (int c = 0; c < 3; ++c)
                {
                    value[c] = peak > 1e-6f ? Saturate(value[c] / peak) : 0.0f;
                }
            }
        }
        return true;
    }

    Result Run(const Request& request)
    {
        const auto start = std::chrono::steady_clock::now();
        Result result;
        result.Signature = request.Signature;
        result.Resolution = std::clamp(request.Resolution, 16, 4096);
#ifdef _WIN32
        // WIC（PNG の読み書き）を使うので、このワーカースレッドで COM を初期化する
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        struct Scope
        {
            bool Active;
            ~Scope()
            {
                if (Active)
                {
                    CoUninitialize();
                }
            }
        } scope{SUCCEEDED(apartment)};
#endif
        Images images;
        // ---- GPU で評価（エンジンの描画と同じ命令列）。待ちきれない / 失敗したときは CPU で評価し直す
        if (request.Gpu)
        {
            std::array<MaterialGraphGpu::Texels, 6> slices;
            if (MaterialGraphGpu::Wait(request.Gpu, 30.0, slices))
            {
                images.Resolution = result.Resolution;
                images.Mask = request.Mask;
                images.EmissivePeak = 1.0f;
                for (size_t slot = 0; slot < kSlotCount && slot < slices.size(); ++slot)
                {
                    if (request.Mask & (1u << slot))
                    {
                        images.Pixels[slot] = std::move(slices[slot]);
                    }
                }
                if (request.Mask & Bit(MaterialTextureSlot::Emissive))
                {
                    auto& pixels = images.Pixels[static_cast<size_t>(MaterialTextureSlot::Emissive)];
                    float peak = request.EmissiveScale;
                    if (peak <= 0.0f)
                    {
                        peak = 0.0f;
                        for (const auto& value : pixels)
                        {
                            peak = (std::max)({peak, value[0], value[1], value[2]});
                        }
                        peak = (std::min)(peak, 65504.0f);
                    }
                    images.EmissivePeak = peak;
                    for (auto& value : pixels)
                    {
                        for (int c = 0; c < 3; ++c)
                        {
                            value[c] = peak > 1e-6f ? Saturate(value[c] / peak) : 0.0f;
                        }
                    }
                }
                result.Gpu = true;
            }
            else if (MaterialGraphGpu::IsCancelled())
            {
                result.Error = "アプリの終了によりベイクを中止しました";
                return result;
            }
            else
            {
                result.Warnings.push_back("GPU で評価できなかったため CPU で評価しました");
            }
        }
        if (!result.Gpu && request.Graph.UsesCustomHlsl())
        {
            result.Error = request.GpuError.empty() ? "GPU evaluation failed for CustomHLSL." : request.GpuError;
            return result;
        }
        // CPU 評価で使うテクスチャとサンプラー（分割評価でも再利用する）
        std::unordered_map<AssetHandle, std::shared_ptr<const MaterialGraphTextures::CpuTexture>> cpuTextures;
        MaterialGraphEval::TextureSampler cpuSampler;
        // 高解像度で多くのスロットを焼くと、全スロットの float4 画像が同時にメモリへ載る（4096px で 1 スロット約 268MB）。
        // 上限を超えるときは、スロットを 1 つずつ評価して書き出し、ピークを 1 スロット分にする。
        bool splitEvaluation = false;
        float splitEmissivePeak = 1.0f;
        if (!result.Gpu)
        {
            // 参照テクスチャをフル解像度で読む（ベイク解像度の 2 倍まで。プレビュー用の 256px キャッシュは使わない）
            auto& textures = cpuTextures;
            const int textureLimit = std::clamp(result.Resolution * 2, 256, 4096);
            for (const auto& [handle, path] : request.TexturePaths)
            {
                auto texture = MaterialGraphTextures::LoadForBake(path, textureLimit);
                if (!texture)
                {
                    result.Warnings.push_back("テクスチャを読み込めません: " + ProceduralIO::ToUtf8(path));
                    continue;
                }
                textures[handle] = std::move(texture);
            }
            cpuSampler = [&cpuTextures](AssetHandle handle, float u, float v, bool raw, float out[4]) {
                const auto found = cpuTextures.find(handle);
                if (found == cpuTextures.end())
                {
                    return false;
                }
                MaterialGraphTextures::SampleTexture(*found->second, u, v, raw, out);
                return true;
            };
            constexpr uint64_t kSplitThresholdBytes = 1ull << 30; // 全スロットの float4 画像の合計が 1GiB を超えたら分割
            const uint64_t pixelCount = static_cast<uint64_t>(result.Resolution) * result.Resolution;
            const uint64_t maskedSlots = std::popcount(request.Mask & ((1u << kSlotCount) - 1u));
            splitEvaluation = maskedSlots > 1 && pixelCount * maskedSlots * sizeof(float) * 4 > kSplitThresholdBytes;
            if (!splitEvaluation && !Evaluate(request, cpuSampler, images, result.Error))
            {
                return result;
            }
        }
        std::error_code filesystemError;
        std::filesystem::create_directories(request.Directory, filesystemError);
        if (filesystemError)
        {
            result.Error = "ベイク先のフォルダを作れません: " + filesystemError.message();
            return result;
        }
        for (size_t slot = 0; slot < kSlotCount; ++slot)
        {
            if (!(request.Mask & (1u << slot)))
            {
                continue;
            }
            const auto slotKind = static_cast<MaterialTextureSlot>(slot);
            if (splitEvaluation)
            {
                // このスロットだけを評価する（前のスロットの画像はすでに書き出して解放済み）
                Request single = request;
                single.Mask = 1u << slot;
                if (!Evaluate(single, cpuSampler, images, result.Error))
                {
                    return result;
                }
                if (slotKind == MaterialTextureSlot::Emissive)
                {
                    splitEmissivePeak = images.EmissivePeak;
                }
            }
            ProcStudio::Image image;
            image.Width = images.Resolution;
            image.Height = images.Resolution;
            image.Pixels.resize(images.Pixels[slot].size());
            for (size_t i = 0; i < image.Pixels.size(); ++i)
            {
                const auto& p = images.Pixels[slot][i];
                image.Pixels[i] = {p[0], p[1], p[2], p[3]};
            }
            images.Pixels[slot].clear();
            images.Pixels[slot].shrink_to_fit();
            ProceduralIO::Encoding encoding = ProceduralIO::Encoding::Linear;
            if (slotKind == MaterialTextureSlot::BaseColor || slotKind == MaterialTextureSlot::Emissive)
            {
                encoding = ProceduralIO::Encoding::Color; // 線形 → sRGB 8 ビット（通常のカラーテクスチャと同じ）
            }
            else if (slotKind == MaterialTextureSlot::Height)
            {
                encoding = ProceduralIO::Encoding::Height; // 16 ビット
            }
            const std::string name = request.Stem + "_" + SlotName(slotKind);
            const auto path = request.Directory / (name + ".png");
            const auto temporary = request.Directory / (name + ".baking.png");
            std::string error;
            if (!ProceduralIO::SaveImageFile(temporary, image, encoding, error))
            {
                result.Error = std::string(SlotName(slotKind)) + ": " + error;
                std::filesystem::remove(temporary, filesystemError);
                return result;
            }
            // 書き終えてから置き換える（エンジンが読み込み途中のファイルを読まないように）
            std::filesystem::rename(temporary, path, filesystemError);
            if (filesystemError)
            {
                std::filesystem::remove(path, filesystemError);
                std::filesystem::rename(temporary, path, filesystemError);
            }
            if (filesystemError)
            {
                result.Error = std::string(SlotName(slotKind)) + ": " + filesystemError.message();
                std::filesystem::remove(temporary, filesystemError);
                return result;
            }
            result.Files[slot] = path;
        }
        result.Mask = request.Mask;
        result.EmissivePeak = splitEvaluation ? splitEmissivePeak : images.EmissivePeak;
        result.Success = true;
        result.Seconds =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return result;
    }

    namespace
    {
        using TextureCache = std::unordered_map<AssetHandle, std::shared_ptr<const MaterialGraphTextures::CpuTexture>>;

        void LoadTextures(const std::unordered_map<AssetHandle, std::filesystem::path>& paths, int limit,
                          TextureCache& textures, std::vector<std::string>* warnings)
        {
            for (const auto& [handle, path] : paths)
            {
                if (textures.contains(handle))
                {
                    continue;
                }
                auto texture = MaterialGraphTextures::LoadForBake(path, limit);
                if (!texture)
                {
                    if (warnings)
                    {
                        warnings->push_back("テクスチャを読み込めません: " + ProceduralIO::ToUtf8(path));
                    }
                    continue;
                }
                textures[handle] = std::move(texture);
            }
        }

        MaterialGraphEval::TextureSampler MakeSampler(const TextureCache& textures)
        {
            return [&textures](AssetHandle handle, float u, float v, bool raw, float out[4]) {
                const auto found = textures.find(handle);
                if (found == textures.end())
                {
                    return false;
                }
                MaterialGraphTextures::SampleTexture(*found->second, u, v, raw, out);
                return true;
            };
        }

        // グラフが参照するテクスチャ（Texture Sample / Convert 系 / 変換済み Convert To Texture）
        std::unordered_map<AssetHandle, std::filesystem::path> GraphTexturePaths(const MaterialGraph& graph)
        {
            std::unordered_map<AssetHandle, std::filesystem::path> paths;
            std::vector<AssetHandle> dependencies;
            graph.CollectTextures(dependencies);
            for (const auto texture : dependencies)
            {
                if (!paths.contains(texture))
                {
                    const auto path = MaterialManager::Registry().Resolve(texture);
                    if (!path.empty())
                    {
                        paths[texture] = path;
                    }
                }
            }
            return paths;
        }
    } // namespace

    namespace
    {
        void MakeSeamless(ProcStudio::Image& image)
        {
            const int width = image.Width;
            const int height = image.Height;
            if (width < 4 || height < 4)
            {
                return;
            }
            // 平均（分散を保つ混ぜ方の中心）
            double mean[4]{};
            for (const auto& p : image.Pixels)
            {
                mean[0] += p.X;
                mean[1] += p.Y;
                mean[2] += p.Z;
                mean[3] += p.W;
            }
            for (double& m : mean)
            {
                m /= static_cast<double>(image.Pixels.size());
            }
            const auto source = image.Pixels;
            const auto at = [&](int x, int y) -> const ProcStudio::Float4& {
                return source[static_cast<size_t>((y % height + height) % height) * width + (x % width + width) % width];
            };
            constexpr float kPi = 3.14159265f;
            for (int y = 0; y < height; ++y)
            {
                const float wy = std::pow(std::sin(kPi * (y + 0.5f) / height), 2.0f); // 中央 1、端 0
                for (int x = 0; x < width; ++x)
                {
                    const float wx = std::pow(std::sin(kPi * (x + 0.5f) / width), 2.0f);
                    const float w[4] = {wx * wy, (1 - wx) * wy, wx * (1 - wy), (1 - wx) * (1 - wy)};
                    const ProcStudio::Float4* p[4] = {&at(x, y), &at(x + width / 2, y), &at(x, y + height / 2),
                                                      &at(x + width / 2, y + height / 2)};
                    const float norm = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2] + w[3] * w[3]);
                    float out[4]{};
                    for (int i = 0; i < 4; ++i)
                    {
                        const float c[4] = {p[i]->X, p[i]->Y, p[i]->Z, p[i]->W};
                        for (int k = 0; k < 4; ++k)
                        {
                            out[k] += w[i] * (c[k] - static_cast<float>(mean[k]));
                        }
                    }
                    auto& target = image.Pixels[static_cast<size_t>(y) * width + x];
                    target.X = Saturate(out[0] / norm + static_cast<float>(mean[0]));
                    target.Y = Saturate(out[1] / norm + static_cast<float>(mean[1]));
                    target.Z = Saturate(out[2] / norm + static_cast<float>(mean[2]));
                    target.W = Saturate(out[3] / norm + static_cast<float>(mean[3]));
                }
            }
        }
    } // namespace

    uint32_t TimeDependentSlots(const MaterialGraph& graph, MaterialGraphPreview::AlphaSource alpha)
    {
        if (graph.NeedsExpansion())
        {
            MaterialGraph expanded;
            std::string error;
            return graph.Expand(expanded, error) ? TimeDependentSlots(expanded, alpha) : 0;
        }
        const MaterialGraphNode* output = nullptr;
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == Kind::Output)
            {
                output = &node;
                break;
            }
        }
        if (!output)
        {
            return 0;
        }
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(graph, topology);
        if (!topology.Animated)
        {
            return 0;
        }
        const auto timed = [&](Pin pin) {
            const auto* source = MaterialGraphEval::ResolveSource(graph, *output, PinIndex(pin));
            if (!source)
            {
                return false;
            }
            const auto found = topology.Index.find(source->Id);
            return found != topology.Index.end() && topology.TimeDependent[found->second] != 0;
        };
        uint32_t mask = 0;
        if (timed(Pin::BaseColor) || (alpha == MaterialGraphPreview::AlphaSource::Opacity && timed(Pin::Opacity)) ||
            (alpha == MaterialGraphPreview::AlphaSource::OpacityMask && timed(Pin::OpacityMask)))
        {
            mask |= Bit(MaterialTextureSlot::BaseColor);
        }
        mask |= timed(Pin::Normal) ? Bit(MaterialTextureSlot::Normal) : 0;
        mask |= (timed(Pin::Metallic) || timed(Pin::Roughness)) ? Bit(MaterialTextureSlot::MetallicRoughness) : 0;
        mask |= timed(Pin::AO) ? Bit(MaterialTextureSlot::AO) : 0;
        mask |= timed(Pin::Emissive) ? Bit(MaterialTextureSlot::Emissive) : 0;
        if (!MaterialGraphEval::ResolveSource(graph, *output, PinIndex(Pin::POM)) && timed(Pin::Height))
        {
            mask |= Bit(MaterialTextureSlot::Height);
        }
        return mask;
    }

    static bool SaveSolidMesh(const NodeRequest& request, ProcStudio::Mesh& mesh, std::string& error,
                              ProcStudio::Mesh* destination)
    {
        if (destination)
        {
            mesh.ComputeNormals();
            *destination = std::move(mesh);
            return true;
        }
        if (mesh.Indices.empty())
        {
            error = "書き出せる地形がありません。洞窟の範囲と地形の厚みを確認してください。";
            return false;
        }
        mesh.ComputeNormals();
        if (ProcStudio::WriteObj(request.File, mesh, false, {}, error))
        {
            return true;
        }
        std::error_code ignored;
        std::filesystem::remove(request.File, ignored);
        auto materialFile = request.File;
        std::filesystem::remove(materialFile.replace_extension(".mtl"), ignored);
        return false;
    }

    static bool WriteCaveTerrain(const NodeRequest& request, const ProcStudio::Image& image,
                                 const MaterialGraphNode& output, Evaluator& evaluator, std::string& error,
                                 const MaterialGraphGpu::Texels& lattice,
                                 ProcStudio::Mesh* destination)
    {
        using namespace DirectX;
        using ProcStudio::Float3;
        const int columns = request.FieldColumns();
        const float size = request.TerrainSize;
        const float thickness = request.TerrainHeight + request.TerrainBaseDepth;
        const int layers = request.FieldLayers();
        const float horizontalStep = size / columns;
        const float verticalStep = thickness / layers;
        // One extra cell around every face lets level-set extraction close at the terrain bounds.
        const int side = columns + 3;
        const int rows = layers + 3;
        const uint32_t slice = side * rows;
        const auto index = [&](int x, int y, int z) { return static_cast<uint32_t>(x + side * y + slice * z); };
        const auto position = [&](uint32_t point) {
            const int x = point % side;
            const int y = (point / side) % rows;
            const int z = point / slice;
            return Float3{(x - 1) * horizontalStep - size * 0.5f,
                          (y - 1) * verticalStep - request.TerrainBaseDepth,
                          (z - 1) * horizontalStep - size * 0.5f};
        };
        const auto heightAt = [&](int x, int z) {
            const auto sampleCoordinate = [&](int coordinate) {
                return std::clamp(static_cast<float>(coordinate - 1) / columns, 0.0f, 1.0f) * (image.Width - 1);
            };
            const float u = sampleCoordinate(x);
            const float v = sampleCoordinate(z);
            const int lowX = static_cast<int>(u);
            const int lowZ = static_cast<int>(v);
            const auto sampleHeight = [&](int px, int pz) {
                const float h = image.Pixels[pz * image.Width + px].X;
                return std::isfinite(h) ? Saturate(h) * request.TerrainHeight : 0.0f;
            };
            const int highX = std::min(lowX + 1, image.Width - 1);
            const int highZ = std::min(lowZ + 1, image.Height - 1);
            return std::lerp(std::lerp(sampleHeight(lowX, lowZ), sampleHeight(highX, lowZ), u - lowX),
                             std::lerp(sampleHeight(lowX, highZ), sampleHeight(highX, highZ), u - lowX), v - lowZ);
        };

        const bool volume = request.Graph.Settings.IsField();
        const bool density = volume && evaluator.Linked(output, PinIndex(Pin::Density));
        const auto scalarPin = volume ? (density ? Pin::Density : Pin::SignedDistance) : Pin::CaveVoid;
        std::vector<float> field(slice * side);
        const float surfaceBias = std::min(horizontalStep, verticalStep) * 1e-4f;
        Context context;
        context.Time = request.Time;
        context.Normal[1] = 1.0f;
        context.Normal[2] = 0.0f;
        context.PixelSize = 1.0f / columns;
        for (int z = 0; z < side; ++z)
        {
            if (MaterialGraphGpu::IsCancelled())
            {
                error = "アプリの終了により洞窟の生成を中止しました";
                return false;
            }
            for (int x = 0; x < side; ++x)
            {
                const float height = volume ? request.TerrainHeight : heightAt(x, z);
                for (int y = 0; y < rows; ++y)
                {
                    const uint32_t point = index(x, y, z);
                    const Float3 p = position(point);
                    context.Position[0] = p.X;
                    context.Position[1] = p.Y;
                    context.Position[2] = p.Z;
                    context.UV[0] = p.X / size + 0.5f;
                    context.UV[1] = p.Z / size + 0.5f;
                    if (lattice.empty())
                        evaluator.Reset(context);
                    const float scalar = lattice.empty() ? evaluator.Input(output, PinIndex(scalarPin), 0).V[0]
                                                         : lattice[point][0];
                    if (!std::isfinite(scalar))
                    {
                        error = "Non-finite field sample.";
                        return false;
                    }
                    const float rock = std::max({std::abs(p.X) - size * 0.5f, std::abs(p.Z) - size * 0.5f,
                                                 p.Y - height, -request.TerrainBaseDepth - p.Y});
                    // Clip to the finite sampling box. Only the zero crossing is used, never a tracing step.
                    const float implicitValue = volume && !density ? scalar : -scalar;
                    field[point] = std::max(rock, implicitValue) - surfaceBias;
                    if (field[point] == 0.0f)
                    {
                        field[point] = surfaceBias;
                    }
                }
            }
        }

        ProcStudio::Mesh mesh;
        // A shared lattice edge produces exactly one vertex, including across neighboring cells.
        std::unordered_map<uint64_t, uint32_t> edgeVertices;
        const auto crossing = [&](uint32_t a, uint32_t b) {
            const uint64_t edge = (static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b);
            const auto found = edgeVertices.find(edge);
            if (found != edgeVertices.end())
            {
                return found->second;
            }
            const auto first = position(a);
            const auto second = position(b);
            const float t = field[a] / (field[a] - field[b]);
            const Float3 p{std::lerp(first.X, second.X, t), std::lerp(first.Y, second.Y, t),
                           std::lerp(first.Z, second.Z, t)};
            const uint32_t vertex = mesh.AddVertex(p, {1, 1, 1}, {p.X / size + 0.5f, p.Z / size + 0.5f});
            edgeVertices.emplace(edge, vertex);
            return vertex;
        };
        const auto vector = [](Float3 p) { return XMVectorSet(p.X, p.Y, p.Z, 0.0f); };
        const auto triangle = [&](uint32_t a, uint32_t b, uint32_t c, FXMVECTOR outward) {
            const auto origin = vector(mesh.Positions[a]);
            const auto normal = XMVector3Cross(vector(mesh.Positions[b]) - origin, vector(mesh.Positions[c]) - origin);
            if (XMVectorGetX(XMVector3Dot(normal, outward)) < 0)
            {
                std::swap(b, c);
            }
            mesh.Indices.insert(mesh.Indices.end(), {a, b, c});
        };
        constexpr uint32_t tetrahedra[][4] = {
            {0, 1, 3, 7}, {0, 3, 2, 7}, {0, 2, 6, 7}, {0, 6, 4, 7}, {0, 4, 5, 7}, {0, 5, 1, 7}};
        for (int z = 0; z + 1 < side; ++z)
        {
            if (MaterialGraphGpu::IsCancelled())
            {
                error = "アプリの終了により洞窟の生成を中止しました";
                return false;
            }
            for (int y = 0; y + 1 < rows; ++y)
            {
                for (int x = 0; x + 1 < side; ++x)
                {
                    const uint32_t a = index(x, y, z);
                    const uint32_t b = a + side;
                    const uint32_t corners[] = {a, a + 1, b, b + 1, a + slice, a + slice + 1, b + slice, b + slice + 1};
                    for (const auto& tetrahedron : tetrahedra)
                    {
                        uint32_t inside[4], outside[4];
                        int solidCount = 0, airCount = 0;
                        for (const uint32_t corner : tetrahedron)
                        {
                            const uint32_t point = corners[corner];
                            if (field[point] < 0)
                            {
                                inside[solidCount++] = point;
                            }
                            else
                            {
                                outside[airCount++] = point;
                            }
                        }
                        if (solidCount == 0 || airCount == 0)
                        {
                            continue;
                        }
                        const auto outward = vector(position(outside[0])) - vector(position(inside[0]));
                        if (solidCount == 2)
                        {
                            const auto first = crossing(inside[0], outside[0]);
                            const auto second = crossing(inside[0], outside[1]);
                            const auto third = crossing(inside[1], outside[1]);
                            const auto fourth = crossing(inside[1], outside[0]);
                            triangle(first, second, third, outward);
                            triangle(first, third, fourth, outward);
                        }
                        else
                        {
                            const uint32_t lone = solidCount == 1 ? inside[0] : outside[0];
                            const auto* opposite = solidCount == 1 ? outside : inside;
                            triangle(crossing(lone, opposite[0]), crossing(lone, opposite[1]),
                                     crossing(lone, opposite[2]), outward);
                        }
                    }
                }
            }
        }
        return SaveSolidMesh(request, mesh, error, destination);
    }

    static bool WriteSolidTerrain(const NodeRequest& request, const ProcStudio::Image& image, std::string& error,
                                  ProcStudio::Mesh* destination)
    {
        ProcStudio::Mesh mesh;
        const uint32_t side = static_cast<uint32_t>(image.Width);
        const uint32_t last = side - 1;
        const ProcStudio::Float3 white{1, 1, 1};
        for (uint32_t z = 0; z < side; ++z)
        {
            for (uint32_t x = 0; x < side; ++x)
            {
                const float u = (x + 0.5f) / side;
                const float v = (z + 0.5f) / side;
                const float height = image.Pixels[z * side + x].X;
                const float y = std::isfinite(height) ? Saturate(height) * request.TerrainHeight : 0.0f;
                const float px = (static_cast<float>(x) / last - 0.5f) * request.TerrainSize;
                const float pz = (static_cast<float>(z) / last - 0.5f) * request.TerrainSize;
                mesh.AddVertex({px, y, pz}, white, {u, v});
            }
        }
        for (uint32_t z = 0; z < last; ++z)
        {
            for (uint32_t x = 0; x < last; ++x)
            {
                const uint32_t a = z * side + x;
                const uint32_t b = a + side;
                mesh.Indices.insert(mesh.Indices.end(), {a, b, a + 1, a + 1, b, b + 1});
            }
        }
        // Walk the perimeter in the direction opposite to the top surface's boundary edges.
        std::vector<uint32_t> rim;
        rim.reserve(last * 4);
        for (uint32_t i = 0; i < last; ++i)
        {
            rim.push_back(i);
        }
        for (uint32_t i = 0; i < last; ++i)
        {
            rim.push_back(i * side + last);
        }
        for (uint32_t i = 0; i < last; ++i)
        {
            rim.push_back(last * side + last - i);
        }
        for (uint32_t i = 0; i < last; ++i)
        {
            rim.push_back((last - i) * side);
        }
        const uint32_t bottom = static_cast<uint32_t>(mesh.Positions.size());
        for (const uint32_t top : rim)
        {
            auto position = mesh.Positions[top];
            position.Y = -request.TerrainBaseDepth;
            mesh.AddVertex(position, white, mesh.UVs[top]);
        }
        const uint32_t center = mesh.AddVertex({0, -request.TerrainBaseDepth, 0}, white, {0.5f, 0.5f});
        for (uint32_t i = 0; i < rim.size(); ++i)
        {
            const uint32_t next = (i + 1) % static_cast<uint32_t>(rim.size());
            const uint32_t a = rim[i];
            const uint32_t b = rim[next];
            const uint32_t c = bottom + i;
            const uint32_t d = bottom + next;
            mesh.Indices.insert(mesh.Indices.end(), {a, b, c, b, d, c, center, c, d});
        }
        return SaveSolidMesh(request, mesh, error, destination);
    }

    bool DisplacementTimeDependent(const MaterialGraph& graph)
    {
        if (graph.NeedsExpansion())
        {
            MaterialGraph expanded;
            std::string error;
            return graph.Expand(expanded, error) && DisplacementTimeDependent(expanded);
        }
        const MaterialGraphNode* output = FindOutputNode(graph);
        if (!output)
        {
            return false;
        }
        const auto* source = MaterialGraphEval::ResolveSource(graph, *output, PinIndex(Pin::Displacement));
        if (!source || source->Kind == Kind::DisplacementMapping)
        {
            return false;
        }
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(graph, topology);
        if (!topology.Animated)
        {
            return false;
        }
        const auto found = topology.Index.find(source->Id);
        return found != topology.Index.end() && topology.TimeDependent[found->second] != 0;
    }

    // Degree-zero 3DGS PLY. Align the local thin Z axis with the outward normal.
    static NodeResult ExportFieldSplats(const NodeRequest& request, const MaterialGraphNode& output)
    {
        NodeResult result;
        result.File = request.File;
        std::array<MaterialGraphGpu::Texels, 6> slices;
        if (!request.Gpu || !MaterialGraphGpu::Wait(request.Gpu, 30.0, slices) ||
            slices[0].empty() || slices[0].size() != slices[1].size())
        {
            result.Error = "GPU field extraction failed. Check VM support and GPU availability.";
            return result;
        }
        const auto* color = MaterialGraphEval::ResolveSource(request.Graph, output, PinIndex(Pin::BaseColor));
        if (color && request.Graph.UsesCustomHlsl(color->Id))
        {
            result.Error = "Splat color requires a CPU-evaluable Base Color.";
            return result;
        }
        TextureCache textures;
        LoadTextures(request.TexturePaths, 512, textures, nullptr);
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(request.Graph, topology);
        Evaluator evaluator(request.Graph, topology, MakeSampler(textures));
        const float sign = evaluator.Linked(output, PinIndex(Pin::Density)) ? -1.0f : 1.0f;
        std::vector<std::array<float, 17>> records;
        for (size_t i = 0; i < slices[0].size(); ++i)
        {
            const auto& p = slices[0][i];
            if (!(p[3] > 0)) continue;
            const auto& g = slices[1][i];
            Context context;
            context.Time = request.Time;
            for (int c = 0; c < 3; ++c)
            {
                context.Position[c] = p[c];
                context.Normal[c] = sign * g[c];
            }
            context.UV[0] = p[0] / request.TerrainSize + 0.5f;
            context.UV[1] = p[2] / request.TerrainSize + 0.5f;
            evaluator.Reset(context);
            const auto rgb = evaluator.Input(output, PinIndex(Pin::BaseColor));
            const auto dc = [&](int c) {
                const float channel = rgb.V[rgb.N == 1 ? 0 : c];
                return (Saturate(channel) - 0.5f) / 0.2820947918f;
            };
            const auto& n = context.Normal;
            const float z = 1.0f + n[2];
            const float length = std::sqrt(z*z + n[0]*n[0] + n[1]*n[1]);
            const float scale = std::log(p[3]);
            records.push_back({p[0], p[1], p[2], n[0], n[1], n[2], dc(0), dc(1), dc(2),
                               std::log(19.0f), scale, scale, scale + std::log(0.15f),
                               length > 0 ? z / length : 0.0f, length > 0 ? -n[1] / length : 1.0f,
                               length > 0 ? n[0] / length : 0.0f, 0.0f});
        }
        if (records.empty())
        {
            result.Error = "No zero crossings in field bounds.";
            return result;
        }
        // Fit the generated surface to the orthographic preview, keeping the PLY at full precision.
        std::array<float, 3> low{records[0][0], records[0][1], records[0][2]}, high = low;
        for (const auto& r : records)
            for (int c = 0; c < 3; ++c)
            {
                low[c] = std::min(low[c], r[c]);
                high[c] = std::max(high[c], r[c]);
            }
        const float span = std::max({high[0]-low[0], high[1]-low[1], high[2]-low[2]}) +
                           5.0f * std::exp(records.front()[10]);
        const size_t count = std::min(records.size(), size_t(MaterialGraphVm::kMaxTexels));
        const auto quantize = [](float v, unsigned limit) { return unsigned(Saturate(v) * limit + 0.5f); };
        for (size_t i = 0; i < count; ++i)
        {
            const auto& r = records[i * records.size() / count];
            const auto coordinate = [&](int c) {
                return quantize(0.5f + (r[c] - (low[c] + high[c]) * 0.5f) / span, 4095);
            };
            const auto byte = [&](int c) { return quantize(r[c] * 0.2820947918f + 0.5f, 255); };
            const auto normal = [&](int c) { return quantize(r[c] * 0.5f + 0.5f, 255); };
            const float sigma = std::exp(r[10]) / span * std::sqrt(float(records.size()) / count);
            result.SplatPreview.push_back({
                float(coordinate(0) | (coordinate(1) << 12)),
                float(coordinate(2) | (quantize(sigma, 4095) << 12)),
                float(normal(3) | (normal(4) << 8) | (normal(5) << 16)),
                float(byte(6) | (byte(7) << 8) | (byte(8) << 16))});
        }
        std::sort(result.SplatPreview.begin(), result.SplatPreview.end(), [](const auto& a, const auto& b) {
            return (unsigned(a[1]) & 4095u) < (unsigned(b[1]) & 4095u);
        });
        result.SplatCount = records.size();
        result.Metrics = MaterialGraphGpu::CompletedFieldMetrics(request.Gpu);
        if (request.PreviewOnly)
        {
            result.Success = true;
            return result;
        }
        std::ofstream file(request.File, std::ios::binary);
        file << "ply\nformat binary_little_endian 1.0\nelement vertex " << records.size() << "\n";
        for (const char* name : {"x","y","z","nx","ny","nz","f_dc_0","f_dc_1","f_dc_2","opacity",
                                 "scale_0","scale_1","scale_2","rot_0","rot_1","rot_2","rot_3"})
            file << "property float " << name << "\n";
        file << "end_header\n";
        file.write(reinterpret_cast<const char*>(records.data()), records.size() * sizeof(records.front()));
        file.close();
        if (!file)
        {
            result.Error = "Failed to write Gaussian PLY.";
            return result;
        }
        result.Success = true;

        return result;
    }

    NodeResult RunNode(const NodeRequest& request, ProcStudio::Mesh* solidMesh)
    {
        const auto start = std::chrono::steady_clock::now();
        NodeResult result;
        result.Node = request.Node;
#ifdef _WIN32
        const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        struct Scope
        {
            bool Active;
            ~Scope()
            {
                if (Active)
                {
                    CoUninitialize();
                }
            }
        } scope{SUCCEEDED(apartment)};
#endif
        const auto* node = request.Graph.FindNode(request.Node);
        if (!node || (node->Kind != Kind::ConvertToTexture && node->Kind != Kind::ConvertToSolid))
        {
            result.Error = "Convert To Texture / Convert To Solid ノードが見つかりません";
            return result;
        }
        if (!request.Graph.Validate(result.Error))
        {
            return result;
        }
        const MaterialGraphNode* caveOutput = nullptr;
        if (request.SolidTerrain)
        {
            for (const auto& candidate : request.Graph.Nodes)
            {
                if (candidate.Kind != Kind::Output)
                {
                    continue;
                }
                const bool volume = request.Graph.Settings.IsField();
                const auto pin = !volume ? Pin::CaveVoid :
                    (MaterialGraphEval::ResolveSource(request.Graph, candidate, PinIndex(Pin::Density)) ?
                        Pin::Density : Pin::SignedDistance);
                const auto* source = MaterialGraphEval::ResolveSource(request.Graph, candidate, PinIndex(pin));
                if (volume && !source)
                {
                    result.Error = "Missing field source.";
                    return result;
                }
                if (source && request.Graph.UsesCustomHlsl(source->Id))
                {
                    result.Error = "CPU field extraction does not support CustomHLSL.";
                    return result;
                }
                if (source)
                {
                    caveOutput = &candidate;
                }
                break;
            }
        }
        const int resolution = std::clamp(request.Resolution, 16, 4096);
        ProcStudio::Image image;
        image.Width = resolution;
        image.Height = resolution;
        image.Pixels.resize(static_cast<size_t>(resolution) * resolution);
        if (request.ExportSplats && caveOutput)
            return ExportFieldSplats(request, *caveOutput);
        MaterialGraphGpu::Texels lattice;
        bool gpuDone = false;
        if (request.Gpu)
        {
            std::array<MaterialGraphGpu::Texels, 6> slices;
            const bool ready = MaterialGraphGpu::Wait(request.Gpu, 30.0, slices);
            if (ready && request.SolidTerrain && request.Graph.Settings.IsField() &&
                slices[0].size() >= static_cast<size_t>(request.FieldSampleCount()))
            {
                lattice = std::move(slices[0]);
                result.FieldGpu = true;
                result.Metrics = MaterialGraphGpu::CompletedFieldMetrics(request.Gpu);
                gpuDone = true;
            }
            else if (ready && slices[0].size() == image.Pixels.size())
            {
                for (size_t i = 0; i < image.Pixels.size(); ++i)
                {
                    const auto& p = slices[0][i];
                    image.Pixels[i] = {p[0], p[1], p[2], p[3]};
                }
                gpuDone = true;
            }
        }
        if (!gpuDone && MaterialGraphGpu::WasDiscarded(request.Gpu))
        {
            result.Error = "シーンの変更により変換を中止しました";
            return result; // The owner is gone; do not bake the same terrain on the CPU.
        }
        if (!gpuDone && MaterialGraphGpu::IsCancelled())
        {
            result.Error = "アプリの終了により変換を中止しました";
            return result;
        }
        if (!gpuDone && request.Graph.UsesCustomHlsl(request.Node))
        {
            result.Error = request.GpuError.empty() ? "GPU evaluation failed for CustomHLSL." : request.GpuError;
            return result;
        }
        TextureCache textures;
        std::vector<std::string> warnings;
        if (!gpuDone || (caveOutput && lattice.empty()))
        {
            LoadTextures(request.TexturePaths, std::clamp(resolution * 2, 256, 4096), textures, &warnings);
        }
        const auto sampler = MakeSampler(textures);
        MaterialGraphEval::Topology topology;
        MaterialGraphEval::BuildTopology(request.Graph, topology);
        const int threads =
            gpuDone ? 1 : std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 32);
        const bool skipImage = gpuDone || (request.SolidTerrain && request.Graph.Settings.IsField());
        std::atomic<int> nextRow{skipImage ? resolution : 0};
        const auto worker = [&]() {
            Evaluator evaluator(request.Graph, topology, sampler);
            for (int y = nextRow.fetch_add(1); y < resolution; y = nextRow.fetch_add(1))
            {
                if (MaterialGraphGpu::IsCancelled())
                {
                    break; // アプリ終了中：残りの行は評価しない（終了処理を待たせない）
                }
                for (int x = 0; x < resolution; ++x)
                {
                    Context context;
                    context.UV[0] = (x + 0.5f) / resolution;
                    context.UV[1] = (y + 0.5f) / resolution;
                    context.Position[0] = context.UV[0] * 2.0f - 1.0f;
                    context.Position[1] = 1.0f - context.UV[1] * 2.0f;
                    context.Position[2] = 0.0f;
                    context.Normal[0] = context.Normal[1] = 0.0f;
                    context.Normal[2] = -1.0f;
                    context.Camera[0] = context.Camera[1] = 0.0f;
                    context.Camera[2] = -1.0f;
                    context.Time = request.Time;
                    context.PixelSize = 1.0f / resolution;
                    evaluator.Reset(context);
                    Value value = Expand(evaluator.Input(*node, 0, 0), 4);
                    if (request.Sampler == MaterialSamplerType::Normal)
                    {
                        for (int c = 0; c < 3; ++c)
                        {
                            value.V[c] = value.V[c] * 0.5f + 0.5f;
                        }
                        value.V[3] = 1.0f;
                    }
                    image.Pixels[static_cast<size_t>(y) * resolution + x] = {Saturate(value.V[0]), Saturate(value.V[1]),
                                                                            Saturate(value.V[2]), Saturate(value.V[3])};
                }
            }
        };
        std::vector<std::thread> pool;
        for (int i = 1; i < threads; ++i)
        {
            pool.emplace_back(worker);
        }
        worker();
        for (auto& thread : pool)
        {
            thread.join();
        }
        if (MaterialGraphGpu::IsCancelled() && !gpuDone)
        {
            result.Error = "アプリの終了により変換を中止しました"; // 途中までの画像は書き出さない
            return result;
        }
        // Convert To Solid：元画像を継ぎ目なしにする（ストキャスティック / トライプラナーは画像を折り返して読むため、
        // 端の不連続がそのまま縞になる）。半周期ずらした 4 枚を、端で 0 になる重みで混ぜる（分散を保つ混ぜ方）
        if (node->Kind == Kind::ConvertToSolid)
        {
            MakeSeamless(image);
        }
        std::error_code filesystemError;
        if (!solidMesh)
        {
            std::filesystem::create_directories(request.File.parent_path(), filesystemError);
        }
        if (request.SolidTerrain)
        {
            if (filesystemError)
            {
                result.Error = filesystemError.message();
                return result;
            }
            if (caveOutput)
            {
                Evaluator evaluator(request.Graph, topology, sampler);
                result.Success = WriteCaveTerrain(request, image, *caveOutput, evaluator, result.Error, lattice, solidMesh);
            }
            else
            {
                result.Success = WriteSolidTerrain(request, image, result.Error, solidMesh);
            }
            result.File = request.File;
            result.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            return result;
        }
        const auto temporary = std::filesystem::path(request.File).replace_extension(".baking.png");
        const auto encoding = request.HeightEncoding ? ProceduralIO::Encoding::Height
                              : request.Sampler == MaterialSamplerType::Color ? ProceduralIO::Encoding::Color
                                                                              : ProceduralIO::Encoding::Linear;
        if (!ProceduralIO::SaveImageFile(temporary, image, encoding, result.Error))
        {
            std::filesystem::remove(temporary, filesystemError);
            return result;
        }
        std::filesystem::rename(temporary, request.File, filesystemError);
        if (filesystemError)
        {
            std::filesystem::remove(request.File, filesystemError);
            std::filesystem::rename(temporary, request.File, filesystemError);
        }
        if (filesystemError)
        {
            result.Error = filesystemError.message();
            std::filesystem::remove(temporary, filesystemError);
            return result;
        }
        result.File = request.File;
        result.Success = true;
        result.Seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        return result;
    }
} // namespace MaterialGraphBake

namespace MaterialGraphLive
{
    namespace
    {
        using MaterialGraphBake::kSlotCount;
        using Alpha = MaterialGraphPreview::AlphaSource;

        struct Source
        {
            MaterialGraph Graph;
            std::array<std::filesystem::path, kSlotCount> Files;
            uint32_t Mask = 0; // 時間に依存し、ベイク済みのスロット
            float EmissivePeak = 1.0f;
            Alpha AlphaMode = Alpha::BaseColor;
            std::unordered_map<AssetHandle, std::filesystem::path> TexturePaths;
            uint64_t Signature = 0;
            MaterialGraphGpu::Pipeline Custom;
            bool RequiresCustom = false;
            uint32_t BakeFlags = 0;
            // Displacement の式を焼いた高さマップ。Time に依存し、CPU で評価できるときだけ LiveDisplacement = true
            std::filesystem::path DisplacementFile;
            bool LiveDisplacement = false;
            MaterialGraphEval::Topology DisplacementTopology;
        };

        struct Entry
        {
            std::shared_ptr<const Source> Data;
            std::shared_ptr<std::unordered_map<AssetHandle, std::shared_ptr<const MaterialGraphTextures::CpuTexture>>>
                Textures;
            std::future<double> Job;
            double NextTime = 0.0;
            double LastSeconds = 0.0;
            bool FromEditor = false;
        };

        std::unordered_map<AssetHandle, Entry> g_Entries;
        std::unordered_map<AssetHandle, bool> g_Checked; // 自動検出済みのマテリアル（true = グラフあり）
        double g_NextDiscovery = 0.0;

        uint64_t Mix(uint64_t hash, uint64_t value)
        {
            return (hash ^ value) * 1099511628211ull;
        }

        uint64_t Signature(const MaterialGraph& graph, const std::array<std::filesystem::path, kSlotCount>& files,
                           const std::filesystem::path& displacementFile, float peak, Alpha alpha)
        {
            uint64_t hash = 14695981039346656037ull;
            for (const unsigned char c : graph.Serialize())
            {
                hash = Mix(hash, c);
            }
            const auto mixPath = [&hash](const std::filesystem::path& file) {
                for (const unsigned char c : file.generic_string())
                {
                    hash = Mix(hash, c);
                }
                hash = Mix(hash, 0xFF);
            };
            for (const auto& file : files)
            {
                mixPath(file);
            }
            mixPath(displacementFile);
            uint32_t bits = 0;
            std::memcpy(&bits, &peak, sizeof(bits));
            hash = Mix(hash, bits);
            return Mix(hash, static_cast<uint64_t>(alpha) + 1);
        }

        // Displacement の式を CPU でライブ評価できるか（Time に依存し、上流に CustomHLSL がない）
        bool DisplacementEvaluable(const MaterialGraph& graph)
        {
            if (!MaterialGraphBake::DisplacementTimeDependent(graph))
            {
                return false;
            }
            const auto* output = MaterialGraphBake::FindOutputNode(graph);
            const auto* source =
                output ? MaterialGraphEval::ResolveSource(graph, *output, static_cast<size_t>(MaterialOutputPin::Displacement))
                       : nullptr;
            return source && !graph.UsesCustomHlsl(source->Id);
        }

        // 描画側へ、ライブベイクで表面や頂点が変わることを伝える。
        void SetRuntimeLiveBake(AssetHandle material, bool surface, bool displacement)
        {
            if (MaterialManager::FindRuntime(material))
            {
                auto& runtime = MaterialManager::GetRuntime(material);
                if (runtime.LiveBakedSurface != surface || runtime.LiveDisplacement != displacement)
                {
                    runtime.LiveBakedSurface = surface;
                    runtime.LiveDisplacement = displacement;
                    ++runtime.Revision;
                }
            }
        }

        // Displacement の式を評価し、焼いた高さマップ（16 ビット、R に高さ）へ書き込む（ワーカースレッド）
        bool WriteDisplacement(const Source& source, const MaterialGraphEval::TextureSampler& sampler, int resolution,
                               float time)
        {
            const auto& topology = source.DisplacementTopology;
            const auto& graph = topology.ExpandedGraph ? *topology.ExpandedGraph : source.Graph;
            const auto* output = MaterialGraphBake::FindOutputNode(graph);
            if (!output)
            {
                return false;
            }
            const size_t displacementPin = static_cast<size_t>(MaterialOutputPin::Displacement);
            constexpr size_t kBytesPerPixel = 4 * sizeof(uint16_t); // RGBA16（ベイクの 16 ビット高さと同じ精度）
            std::vector<uint8_t> bytes(static_cast<size_t>(resolution) * resolution * kBytesPerPixel);
            MaterialGraphEval::Evaluator evaluator(source.Graph, topology, sampler);
            for (int y = 0; y < resolution; ++y)
            {
                if (MaterialGraphGpu::IsCancelled())
                {
                    return false;
                }
                for (int x = 0; x < resolution; ++x)
                {
                    evaluator.Reset(MaterialGraphBake::PixelContext(x, y, resolution, time));
                    const float height = MaterialGraphBake::Saturate(evaluator.Input(*output, displacementPin, 0).V[0]);
                    const uint16_t value = static_cast<uint16_t>(std::lround(height * 65535.0f));
                    const uint16_t texel[4] = {value, value, value, 65535};
                    std::memcpy(&bytes[(static_cast<size_t>(y) * resolution + x) * kBytesPerPixel], texel,
                                sizeof(texel));
                }
            }
            if (MaterialGraphGpu::IsCancelled())
            {
                return false;
            }
            TextureManager::UpdateDynamicPixels(source.DisplacementFile, resolution, resolution, 2, false,
                                                std::move(bytes));
            return true;
        }

        void Set(AssetHandle material, const MaterialGraph& graph,
                 const std::array<std::filesystem::path, kSlotCount>& files,
                 const std::filesystem::path& displacementFile, float emissivePeak, Alpha alpha, bool fromEditor)
        {
            const uint64_t signature = Signature(graph, files, displacementFile, emissivePeak, alpha);
            auto& entry = g_Entries[material];
            entry.FromEditor |= fromEditor;
            if (entry.Data && entry.Data->Signature == signature)
            {
                return;
            }
            auto source = std::make_shared<Source>();
            source->Graph = graph;
            source->Files = files;
            source->EmissivePeak = emissivePeak > 1e-6f ? emissivePeak : 1.0f;
            source->AlphaMode = alpha;
            source->Signature = signature;
            uint32_t baked = 0;
            for (size_t slot = 0; slot < kSlotCount; ++slot)
            {
                baked |= files[slot].empty() ? 0u : (1u << slot);
            }
            source->Mask = MaterialGraphBake::TimeDependentSlots(graph, alpha) & baked;
            source->DisplacementFile = displacementFile;
            source->LiveDisplacement = !displacementFile.empty() && DisplacementEvaluable(graph);
            if (source->LiveDisplacement)
            {
                MaterialGraphEval::BuildTopology(source->Graph, source->DisplacementTopology);
            }
            source->RequiresCustom = graph.UsesCustomHlsl();
            if (source->RequiresCustom && source->Mask && graph.Settings.LiveUpdate)
            {
                const auto program = MaterialGraphCompiler::GenerateGpu(graph, &MaterialManager::ResolveGraphTexture);
                std::string error;
                source->Custom = MaterialGraphGpu::CompileCustom(program, error);
                source->BakeFlags = static_cast<uint32_t>(alpha);
                for (const auto& node : graph.Nodes)
                {
                    if (node.Kind != MaterialNodeKind::Output)
                    {
                        continue;
                    }
                    const auto* normal = MaterialGraphEval::ResolveSource(graph, node, static_cast<size_t>(MaterialOutputPin::Normal));
                    if (normal && normal->Kind == MaterialNodeKind::TextureSample && normal->SplitPins.empty() &&
                        static_cast<int>(normal->Value[0]) == static_cast<int>(MaterialSamplerType::Color))
                    {
                        source->BakeFlags |= 4u;
                    }
                    break;
                }
            }
            source->TexturePaths = MaterialGraphBake::GraphTexturePaths(graph);
            const bool sameTextures = entry.Data && entry.Data->TexturePaths == source->TexturePaths;
            entry.Data = std::move(source);
            if (!sameTextures || !entry.Textures)
            {
                entry.Textures = std::make_shared<
                    std::unordered_map<AssetHandle, std::shared_ptr<const MaterialGraphTextures::CpuTexture>>>();
            }
            entry.NextTime = 0.0;
        }

        // 1 回分の評価 → テクスチャへ書き込み（ワーカースレッド）
        double Evaluate(std::shared_ptr<const Source> source,
                        std::shared_ptr<std::unordered_map<AssetHandle,
                                                           std::shared_ptr<const MaterialGraphTextures::CpuTexture>>>
                            textures,
                        float time, const std::shared_ptr<MaterialGraphGpu::Job>& gpu, bool slots,
                        bool displacement)
        {
            const auto start = std::chrono::steady_clock::now();
#ifdef _WIN32
            const HANDLE thread = GetCurrentThread();
            const int priority = GetThreadPriority(thread);
            // 描画の CPU 提出を優先し、プールへ戻る前にワーカーの優先度を復元する。
            const bool lowerPriority = priority != THREAD_PRIORITY_ERROR_RETURN && priority > THREAD_PRIORITY_BELOW_NORMAL &&
                                       SetThreadPriority(thread, THREAD_PRIORITY_BELOW_NORMAL);
            const HRESULT apartment = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            struct Scope
            {
                bool Active;
                HANDLE Thread;
                int Priority;
                bool RestorePriority;
                ~Scope()
                {
                    if (Active)
                    {
                        CoUninitialize();
                    }
                    if (RestorePriority)
                    {
                        SetThreadPriority(Thread, Priority);
                    }
                }
            } scope{SUCCEEDED(apartment), thread, priority, lowerPriority};
#endif
            const auto& settings = source->Graph.Settings;
            const int resolution = std::clamp(settings.LiveResolution, 32, 1024);

            const uint32_t slotMask = slots ? source->Mask : 0;
            MaterialGraphBake::Images images;
            const bool cpuEvaluation = (slotMask != 0 && !gpu) || displacement;
            if (cpuEvaluation)
            {
                MaterialGraphBake::LoadTextures(source->TexturePaths, std::clamp(resolution * 2, 256, 2048),
                                                *textures, nullptr);
            }
            const auto sampler = MaterialGraphBake::MakeSampler(*textures);
            // slotMask == 0：スロットは更新しない（描画時評価中 / 時間に依存しない）。Displacement だけを書き込む
            if (slotMask != 0 && gpu)
            {
                if (!MaterialGraphGpu::Wait(gpu, 5.0, images.Pixels))
                {
                    return -1.0;
                }
                if (source->Mask & (1u << static_cast<size_t>(MaterialTextureSlot::Emissive)))
                {
                    for (auto& pixel : images.Pixels[static_cast<size_t>(MaterialTextureSlot::Emissive)])
                    {
                        for (size_t c = 0; c < 3; ++c)
                        {
                            pixel[c] /= source->EmissivePeak;
                        }
                    }
                }
            }
            else if (slotMask != 0)
            {
                MaterialGraphBake::Request request;
                request.Graph = source->Graph;
                request.Mask = slotMask;
                request.Alpha = source->AlphaMode;
                request.Resolution = resolution;
                request.Time = time;
                request.EmissiveScale = source->EmissivePeak;
                request.Threads = 1;
                std::string error;
                if (!MaterialGraphBake::Evaluate(request, sampler, images, error))
                {
                    return -1.0;
                }
            }
            for (size_t slot = 0; slot < kSlotCount; ++slot)
            {
                if (!(slotMask & (1u << slot)) || images.Pixels[slot].empty())
                {
                    continue;
                }
                const auto kind = static_cast<MaterialTextureSlot>(slot);
                const bool color = kind == MaterialTextureSlot::BaseColor || kind == MaterialTextureSlot::Emissive;
                const bool wide = kind == MaterialTextureSlot::Height; // ベイクと同じ 16 ビット
                const auto& pixels = images.Pixels[slot];
                std::vector<uint8_t> bytes(pixels.size() * 4 * (wide ? 2 : 1));
                for (size_t i = 0; i < pixels.size(); ++i)
                {
                    for (int c = 0; c < 4; ++c)
                    {
                        float v = std::clamp(std::isfinite(pixels[i][c]) ? pixels[i][c] : 0.0f, 0.0f, 1.0f);
                        if (color && c < 3)
                        {
                            v = MaterialGraphEval::LinearToSrgb(v);
                        }
                        if (wide)
                        {
                            const uint16_t value = static_cast<uint16_t>(std::lround(v * 65535.0f));
                            std::memcpy(&bytes[(i * 4 + c) * 2], &value, sizeof(value));
                        }
                        else
                        {
                            bytes[i * 4 + c] = static_cast<uint8_t>(std::lround(v * 255.0f));
                        }
                    }
                }
                TextureManager::UpdateDynamicPixels(source->Files[slot], resolution, resolution, wide ? 2 : 1, color,
                                                    std::move(bytes));
            }
            if (displacement && !WriteDisplacement(*source, sampler, resolution, time))
            {
                return -1.0;
            }
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }

        Alpha AlphaFor(const MaterialGraph& graph)
        {
            const int mode = graph.Settings.Mode >= 0 ? graph.Settings.Mode : graph.Settings.Surface;
            if (mode == static_cast<int>(MaterialGraphMode::Masked))
            {
                return Alpha::OpacityMask;
            }
            if (mode == static_cast<int>(MaterialGraphMode::Translucent) || mode == static_cast<int>(MaterialGraphMode::Glass))
            {
                return Alpha::Opacity;
            }
            return Alpha::BaseColor;
        }

        // エディターで開いていないマテリアル：シーンで使われているマテリアルの .graph.json を読み、Time を使っていれば登録する
        void Discover()
        {
            std::unordered_map<AssetHandle, bool> seen;
            for (EntityID entity : World::GetView<MaterialComponent>())
            {
                const auto& component = ComponentManager::GetComponentUnchecked<MaterialComponent>(entity);
                for (size_t slot = 0; slot < component.MaterialSlots.size(); ++slot)
                {
                    const AssetHandle handle = component.MaterialSlots[slot];
                    if (handle == 0 || seen.contains(handle) || g_Checked.contains(handle))
                    {
                        seen[handle] = true;
                        continue;
                    }
                    seen[handle] = true;
                    g_Checked[handle] = false;
                    const auto materialPath = MaterialManager::Registry().Resolve(handle);
                    if (materialPath.empty())
                    {
                        continue;
                    }
                    auto graphPath = materialPath;
                    graphPath += ".graph.json";
                    std::error_code error;
                    if (!std::filesystem::exists(graphPath, error))
                    {
                        continue;
                    }
                    MaterialGraph graph;
                    std::string loadError;
                    if (!MaterialGraph::Load(graphPath, graph, loadError) || !graph.Settings.LiveUpdate)
                    {
                        continue;
                    }
                    const auto* runtime = MaterialManager::FindRuntime(handle);
                    if (!runtime)
                    {
                        continue;
                    }
                    // ベイク済み（<マテリアル名>_GraphBake フォルダの）テクスチャだけを書き換える
                    const auto bakeDirectory = materialPath.parent_path() / (materialPath.stem().string() + "_GraphBake");
                    const auto bakedPath = [&](AssetHandle texture) {
                        const auto path = texture ? MaterialManager::Registry().Resolve(texture) : std::filesystem::path{};
                        const bool baked =
                            !path.empty() && path.parent_path().lexically_normal() == bakeDirectory.lexically_normal();
                        return baked ? path : std::filesystem::path{};
                    };
                    std::array<std::filesystem::path, kSlotCount> files{};
                    uint32_t bakedMask = 0;
                    for (size_t textureSlot = 0; textureSlot < kSlotCount; ++textureSlot)
                    {
                        files[textureSlot] = bakedPath(runtime->Editing.Textures[textureSlot]);
                        bakedMask |= files[textureSlot].empty() ? 0u : (1u << textureSlot);
                    }
                    const auto displacementFile = bakedPath(runtime->Editing.DisplacementMap);
                    const Alpha alpha = AlphaFor(graph);
                    const bool liveSlots = (MaterialGraphBake::TimeDependentSlots(graph, alpha) & bakedMask) != 0;
                    const bool liveDisplacement = !displacementFile.empty() && DisplacementEvaluable(graph);
                    if (!liveSlots && !liveDisplacement)
                    {
                        continue;
                    }
                    g_Checked[handle] = true;
                    if (!g_Entries.contains(handle) || !g_Entries[handle].FromEditor)
                    {
                        Set(handle, graph, files, displacementFile, runtime->Editing.EmissiveIntensity, alpha, false);
                    }
                }
            }
        }
    } // namespace

    void Register(AssetHandle material, const MaterialGraph& graph,
                  const std::array<std::filesystem::path, MaterialGraphBake::kSlotCount>& files, float emissivePeak,
                  MaterialGraphPreview::AlphaSource alpha, const std::filesystem::path& displacementFile)
    {
        Set(material, graph, files, displacementFile, emissivePeak, alpha, true);
    }

    void Unregister(AssetHandle material)
    {
        const auto found = g_Entries.find(material);
        if (found == g_Entries.end())
        {
            return;
        }
        if (found->second.Job.valid())
        {
            found->second.Job.wait();
        }
        g_Entries.erase(found);
        g_Checked.erase(material);
        SetRuntimeLiveBake(material, false, false);
    }

    void Update(double time)
    {
        if (time >= g_NextDiscovery)
        {
            g_NextDiscovery = time + 2.0;
            Discover();
        }
        const float graphTime = MaterialManager::GraphTime();
        for (auto& [handle, entry] : g_Entries)
        {
            if (entry.Job.valid())
            {
                if (entry.Job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                {
                    continue; // 前回の評価中（追いつかないときは自然に間引かれる）
                }
                entry.LastSeconds = entry.Job.get();
            }
            const bool liveUpdate = entry.Data && entry.Data->Graph.Settings.LiveUpdate;
            // 描画時評価（GPU）が動いているマテリアルは、シェーダーが毎フレーム計算するのでスロットの CPU 更新は不要。
            // ディスプレイスメントはシェーダーが高さマップを読むので、描画時評価中も書き込み続ける
            bool slots = liveUpdate && entry.Data->Mask != 0 && !MaterialManager::IsGraphProgramActive(handle);
            const bool displacement = liveUpdate && entry.Data->LiveDisplacement;
            SetRuntimeLiveBake(handle, slots, displacement);
            if ((!slots && !displacement) || time < entry.NextTime)
            {
                continue;
            }
            const float rate = std::clamp(entry.Data->Graph.Settings.LiveRate, 1.0f, 120.0f);
            entry.NextTime = time + 1.0 / rate;
            std::shared_ptr<MaterialGraphGpu::Job> gpu;
            if (slots && entry.Data->RequiresCustom)
            {
                if (entry.Data->Custom)
                {
                    MaterialGraphGpu::BakeDesc desc;
                    desc.Custom = entry.Data->Custom;
                    desc.Resolution = std::clamp(entry.Data->Graph.Settings.LiveResolution, 32, 1024);
                    desc.Time = graphTime;
                    desc.Flags = entry.Data->BakeFlags;
                    desc.SlotMask = entry.Data->Mask;
                    gpu = MaterialGraphGpu::Submit(std::move(desc));
                }
                // CustomHLSL を CPU では評価できないので、GPU に出せなかったらスロットは今回見送る
                slots = gpu != nullptr;
                if (!slots && !displacement)
                {
                    continue;
                }
            }
            entry.Job = std::async(std::launch::async, [data = entry.Data, textures = entry.Textures, graphTime, gpu,
                                                        slots, displacement] {
                return Evaluate(data, textures, graphTime, gpu, slots, displacement);
            });
        }
    }

    void Shutdown()
    {
        for (auto& [handle, entry] : g_Entries)
        {
            if (entry.Job.valid())
            {
                entry.Job.wait();
            }
        }
        g_Entries.clear();
        g_Checked.clear();
    }

    uint32_t ActiveSlots(AssetHandle material)
    {
        const auto found = g_Entries.find(material);
        return found != g_Entries.end() && found->second.Data && found->second.Data->Graph.Settings.LiveUpdate &&
                       !MaterialManager::IsGraphProgramActive(material)
                   ? found->second.Data->Mask
                   : 0;
    }

    bool DisplacementActive(AssetHandle material)
    {
        const auto found = g_Entries.find(material);
        return found != g_Entries.end() && found->second.Data && found->second.Data->Graph.Settings.LiveUpdate &&
               found->second.Data->LiveDisplacement;
    }

    double LastSeconds(AssetHandle material)
    {
        const auto found = g_Entries.find(material);
        return found != g_Entries.end() ? found->second.LastSeconds : 0.0;
    }
} // namespace MaterialGraphLive

