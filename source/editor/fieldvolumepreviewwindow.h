#pragma once

#include "imgui.h"
#include "rendering/field/fieldvolumepreview.h"
#include "rendering/field/fieldvolumeasset.h"
#include "rendering/field/fieldvolumeeditorpreview.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
#include <optional>
#include <string>
#include <utility>

namespace FieldVolumePreviewWindow
{
    namespace Preview = UnifiedField::FieldVolumePreview;
    namespace Assets = UnifiedField::FieldVolumeAsset;
    struct Files
    {
        void (*save)(const Assets::Recipe&, std::string&) = nullptr;
        bool (*load)(Assets::Recipe&, std::string&) = nullptr;
    };
    namespace Gpu = UnifiedField::FieldVolumeEditorPreview;
    struct PreviewBackend
    {
        bool (*queue)(const Preview::Request&) noexcept = nullptr;
        Gpu::Outcome (*read)(std::uint64_t, Preview::Image&) noexcept = nullptr;
    };
    inline constexpr unsigned MaxWidth = 96, MaxHeight = 64, MaxRaySamples = 48;

    // Main-thread session. At most one worker plus the latest waiting request.
    // Like a texture view, editing a control leaves the last useful image in
    // place. All workers use CPU-only data, with no ImGui or scene access.
    class Session
    {
      public:
        Session() = default;
        ~Session() { Shutdown(); }
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;

        bool Queue(Preview::Request request) noexcept
        {
            if (stopping_.load(std::memory_order_relaxed))
                return false;
            if (!request.width || !request.height || !request.samplesPerRay)
            {
                status_ = Preview::Status::InvalidRequest;
                return false;
            }
            if (request.width > MaxWidth || request.height > MaxHeight || request.samplesPerRay > MaxRaySamples ||
                Revision() == (std::numeric_limits<std::uint64_t>::max)())
            {
                status_ = Preview::Status::LimitExceeded;
                return false;
            }
            request.revision = Revision() + 1;
            pending_ = request;
            desired_.store(request.revision, std::memory_order_release);
            status_ = Preview::Status::Ok;
            return true;
        }

        void Tick(const PreviewBackend& backend = {})
        {
            if (stopping_.load(std::memory_order_relaxed))
                return;
            std::uint64_t fallbackRevision = 0;
            if (gpuRequest_)
            {
                if (gpuRequest_->revision != Revision())
                    gpuRequest_.reset();
                else
                {
                    Preview::Image ready;
                    const auto outcome = backend.read ? backend.read(gpuRequest_->revision, ready) : Gpu::Outcome::Fallback;
                    if (outcome != Gpu::Outcome::Pending)
                    {
                        const bool installed = outcome == Gpu::Outcome::Ready &&
                            ready.revision == gpuRequest_->revision && ready.width == gpuRequest_->width &&
                            ready.height == gpuRequest_->height && Apply(std::move(ready), true);
                        if (!installed)
                        {
                            // Only this same current request may fall back.
                            // Do not repeatedly retry its failed GPU launch.
                            fallbackRevision = gpuRequest_->revision;
                            pending_ = *gpuRequest_;
                        }
                        gpuRequest_.reset();
                    }
                }
            }
            if (job_.valid() && job_.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
            {
                // get() cannot wait here; no not-ready future is replaced
                // or destroyed as part of a UI edit.
                try
                {
                    auto finished = job_.get();
                    if (finished.revision == Revision())
                    {
                        status_ = finished.status;
                        if (status_ == Preview::Status::Ok)
                            (void)Apply(std::move(finished.linear), false);
                    }
                }
                catch (...)
                {
                    if (active_ == Revision())
                        status_ = Preview::Status::InvalidSample;
                }
                active_ = 0;
            }

            if (job_.valid() || !pending_)
                return;
            const auto next = *pending_;
            pending_.reset();
            if (next.revision != fallbackRevision && backend.queue && backend.read && backend.queue(next))
            {
                gpuRequest_ = next;
                status_ = Preview::Status::Ok;
                return;
            }
            try
            {
                job_ = std::async(std::launch::async, [this, next] {
                    JobResult result;
                    result.revision = next.revision;
                    result.status = Preview::Build(next, [this](std::uint64_t id) {
                        return stopping_.load(std::memory_order_acquire) ||
                               desired_.load(std::memory_order_acquire) != id;
                    }, result.linear);
                    return result;
                });
                active_ = next.revision;
            }
            catch (...)
            {
                status_ = Preview::Status::LimitExceeded;
            }
        }

        bool SetExposure(double exposure)
        {
            if (!(exposure >= -8.0 && exposure <= 8.0))
                return false;
            if (HasImage() && exposure != exposure_)
            {
                Preview::DisplayImage display;
                if (Preview::MakeDisplay(linear_, exposure, display) != Preview::Status::Ok)
                    return false;
                display_ = std::move(display);
            }
            exposure_ = exposure;
            return true;
        }

        void SetOpacityView(bool enabled) noexcept { opacityView_ = enabled; }
        bool OpacityView() const noexcept { return opacityView_; }
        double Exposure() const noexcept { return exposure_; }
        bool HasImage() const noexcept { return !linear_.pixels.empty(); }
        bool Busy() const noexcept { return job_.valid() || pending_.has_value() || gpuRequest_.has_value(); }
        bool DisplayIsGpu() const noexcept { return displayGpu_; }
        std::uint64_t Revision() const noexcept { return desired_.load(std::memory_order_relaxed); }
        Preview::Status Status() const noexcept { return status_; }
        const Preview::Image& Linear() const noexcept { return linear_; }
        const Preview::DisplayImage& Display() const noexcept { return display_; }

        // Controlled shutdown only; never call when changing tabs or settings.
        // Join before releasing the cancel atomics the worker reads.
        void Shutdown() noexcept
        {
            stopping_.store(true, std::memory_order_release);
            pending_.reset();
            gpuRequest_.reset();
            if (job_.valid())
            {
                try { (void)job_.get(); }
                catch (...) {}
            }
            active_ = 0;
        }

      private:
        bool Apply(Preview::Image&& image, bool fromGpu)
        {
            Preview::DisplayImage display;
            status_ = Preview::MakeDisplay(image, exposure_, display);
            if (status_ != Preview::Status::Ok)
                return false;
            linear_ = std::move(image);
            display_ = std::move(display);
            displayGpu_ = fromGpu;
            return true;
        }

        struct JobResult
        {
            std::uint64_t revision = 0;
            Preview::Status status = Preview::Status::InvalidSample;
            Preview::Image linear;
        };

        std::atomic<std::uint64_t> desired_{0};
        std::atomic<bool> stopping_{false};
        std::optional<Preview::Request> pending_;
        std::optional<Preview::Request> gpuRequest_;
        bool displayGpu_ = false;
        std::future<JobResult> job_;
        std::uint64_t active_ = 0;

        Preview::Image linear_;
        Preview::DisplayImage display_;
        Preview::Status status_ = Preview::Status::Ok;
        double exposure_ = 0;
        bool opacityView_ = false;
    };

    namespace Detail
    {
        inline unsigned DrawCanvas(const Session& session)
        {
            if (!session.HasImage())
                return 0;
            const auto& image = session.Linear();
            const auto& display = session.Display();
            const float available = ImGui::GetContentRegionAvail().x;
            if (!(available > 0))
                return 0;
            float scale = (std::min)(5.0f, available / image.width);
            if (scale >= 1)
                scale = std::floor(scale);
            const ImVec2 size(image.width * scale, image.height * scale);
            ImGui::InvisibleButton("##CpuVolumeImage", size);
            const ImVec2 topLeft = ImGui::GetItemRectMin(), bottomRight = ImGui::GetItemRectMax();
            if (!ImGui::IsItemVisible())
                return 0;
            auto* list = ImGui::GetWindowDrawList();
            constexpr ImU32 black = IM_COL32(0, 0, 0, 255);
            list->AddRectFilled(topLeft, bottomRight, black);

            const auto color = [&](std::size_t index)
            {
                if (session.OpacityView())
                {
                    const auto gray = static_cast<unsigned>(image.pixels[index].opacity * 255.0f + 0.5f);
                    return IM_COL32(gray, gray, gray, 255);
                }
                const auto pixel = display.pixels[index];
                return IM_COL32(pixel.r, pixel.g, pixel.b, 255);
            };

            // Consecutive equal pixels share a rectangle. Skip black because
            // the full canvas already has a black backing. No texture upload
            // or renderer/backend changes, and no more than one quad per pixel.
            unsigned drawn = 0;
            for (unsigned y = 0; y < image.height; ++y)
            {
                unsigned x = 0;
                const std::size_t offset = static_cast<std::size_t>(y) * image.width;
                while (x < image.width)
                {
                    const ImU32 c = color(offset + x);
                    unsigned stop = x + 1;
                    while (stop < image.width && color(offset + stop) == c)
                        ++stop;
                    if (c != black)
                    {
                        list->AddRectFilled({topLeft.x + x * scale, topLeft.y + y * scale},
                                            {topLeft.x + stop * scale, topLeft.y + (y + 1) * scale}, c);
                        ++drawn;
                    }
                    x = stop;
                }
            }
            return drawn;
        }

        struct Quality { unsigned width, height, samples; };
        inline constexpr std::array<Quality, 3> Sizes{{{64, 40, 16}, {80, 56, 24}, {96, 64, 48}}};
        inline constexpr const char* QualityLabels[]{"軽い", "標準", "細かい"};
        inline constexpr const char* ProjectionLabels[]{"正投影", "透視投影"};

        struct Controls
        {
            Session session;
            int quality = 1, projection = 0;
            Assets::Recipe recipe{};
            std::string fileStatus;
            float yawDegrees = 0, pitchDegrees = 0, exposure = 0;
            bool opacity = false, requested = false;

            Preview::Request Request() const noexcept
            {
                const auto size = Sizes[static_cast<std::size_t>(quality)];
                constexpr double pi = 3.14159265358979323846;
                Preview::Request r;
                r.width = size.width;
                r.height = size.height;
                r.samplesPerRay = size.samples;
                r.projection = projection == 0 ? Preview::Projection::Orthographic : Preview::Projection::Perspective;
                r.yawRadians = (static_cast<double>(yawDegrees) / 180.0) * pi;
                r.pitchRadians = (static_cast<double>(pitchDegrees) / 180.0) * pi;
                r.seed = recipe.seed;
                r.halfExtentMetres = recipe.halfExtentMetres;
                r.emissionIntensity = recipe.emissionIntensity;
                return r;
            }
        };

        inline Controls& View()
        {
            static Controls state;
            return state;
        }
    }

    // Call inside the Field Studio volume tab. Draws an ordinary ImGui canvas,
    // not an engine volume. The optional .fieldvolume file contains only
    // recipe parameters, not session or scene state.
    inline void Draw(const Files& files = {}, const PreviewBackend& backend = {})
    {
        auto& state = Detail::View();
        auto& session = state.session;
        ImGui::PushID("CPUFieldVolumePreview");
        ImGui::SeparatorText("Glowing Nebula");
        ImGui::TextWrapped("発光と吸収のプレビューです。シーンには追加しません。");
        bool dirty = ImGui::InputScalar("シード", ImGuiDataType_U32, &state.recipe.seed);
        dirty |= ImGui::Combo("画質", &state.quality, Detail::QualityLabels,
                             static_cast<int>(Detail::Sizes.size()));
        dirty |= ImGui::Combo("投影", &state.projection, Detail::ProjectionLabels, 2);
        dirty |= ImGui::SliderFloat("水平角", &state.yawDegrees, -180.0f, 180.0f, "%.0f°",
                                    ImGuiSliderFlags_AlwaysClamp);
        dirty |= ImGui::SliderFloat("上下角", &state.pitchDegrees, -90.0f, 90.0f, "%.0f°",
                                    ImGuiSliderFlags_AlwaysClamp);
        constexpr double minEmission = 0.0, maxEmission = UnifiedField::FieldVolumePresets::NebulaMaxEmissionIntensity;
        dirty |= ImGui::SliderScalar("発光強度", ImGuiDataType_Double, &state.recipe.emissionIntensity,
                                     &minEmission, &maxEmission, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::TreeNode("物理サイズ"))
        {
            constexpr double low = 0.5, high = 8192.0;
            auto& radius = state.recipe.halfExtentMetres;
            dirty |= ImGui::SliderScalar("半径 X (m)", ImGuiDataType_Double, &radius.x, &low, &high,
                                         "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
            dirty |= ImGui::SliderScalar("半径 Y (m)", ImGuiDataType_Double, &radius.y, &low, &high,
                                         "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
            dirty |= ImGui::SliderScalar("半径 Z (m)", ImGuiDataType_Double, &radius.z, &low, &high,
                                         "%.3f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
            ImGui::TreePop();
        }
        if (files.save && ImGui::Button("レシピを保存"))
            files.save(state.recipe, state.fileStatus);
        if (files.load)
        {
            if (files.save) ImGui::SameLine();
            if (ImGui::Button("レシピを開く"))
            {
                auto candidate = state.recipe;
                if (files.load(candidate, state.fileStatus) && Assets::Validate(candidate))
                {
                    state.recipe = candidate;
                    dirty = true;
                }
            }
        }
        if (!state.fileStatus.empty())
            ImGui::TextWrapped("%s", state.fileStatus.c_str());
        if (ImGui::SliderFloat("表示露出", &state.exposure, -5.0f, 5.0f, "%+.1f EV",
                              ImGuiSliderFlags_AlwaysClamp) && !session.SetExposure(state.exposure))
            state.exposure = static_cast<float>(session.Exposure());
        if (ImGui::Checkbox("不透明度を表示", &state.opacity))
            session.SetOpacityView(state.opacity);
        const bool regenerate = ImGui::Button("再生成");
        if (dirty || !state.requested || regenerate)
            state.requested = session.Queue(state.Request());
        session.Tick(backend);

        if (session.Busy())
            ImGui::TextUnformatted(session.HasImage() ? "更新中。前の画像を表示しています。" : "生成中…");
        else if (session.Status() != Preview::Status::Ok)
            ImGui::TextUnformatted("プレビューを更新できませんでした。設定を見直してください。");
        if (session.HasImage())
        {
            (void)Detail::DrawCanvas(session);
            const auto& image = session.Linear();
            if (session.DisplayIsGpu())
                ImGui::TextDisabled("%u x %u  /  GPU preview", image.width, image.height);
            else
                ImGui::TextDisabled("%u x %u  /  %u samples", image.width, image.height, image.sampleEvaluations);
        }
        ImGui::PopID();
    }

    inline void Shutdown() noexcept { Detail::View().session.Shutdown(); }
}
