#pragma once

#include "fieldopticaltexture.h"
#include "fieldvolumepreview.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <limits>
#include <optional>
#include <utility>

namespace UnifiedField::FieldOpticalPreviewJob
{
    namespace View = FieldVolumePreview;
    using FieldOpticalTexture::PackedTexture;

    inline constexpr unsigned Nodes = 32, MaxWidth = 128, MaxHeight = 80, MaxSteps = 64, Threads = 64;
    inline constexpr std::size_t BytesPerPixel = 8, UploadBytes = Nodes * Nodes * Nodes * BytesPerPixel;
    inline constexpr std::size_t ReadbackPitch = 1024, ReadbackBytes = ReadbackPitch * MaxHeight;
    inline constexpr std::uint64_t HardPhysicalBytes = 1024 * 1024;
    inline constexpr std::uint64_t BadFence = (std::numeric_limits<std::uint64_t>::max)();
    static_assert(ReadbackPitch == MaxWidth * BytesPerPixel && ReadbackPitch % 256 == 0);

    // Exactly b0 from UnifiedFieldOpticalFroxelPreviewCS.hlsl; four bytes per scalar.
    struct alignas(16) Constants
    {
        std::array<float,4> eyePerspective{}, rightHalfWidth{}, upHalfHeight{}, forwardDepth{}, lower{}, upper{};
        std::array<std::uint32_t,4> shapeEnabled{}, extentSteps{};
    };
    static_assert(sizeof(Constants) == 128 && offsetof(Constants, shapeEnabled) == 96 &&
        offsetof(Constants, extentSteps) == 112);

    struct Stamp
    {
        std::uint64_t listSerial = 0, fence = 0;
        bool operator==(Stamp other) const noexcept { return listSerial == other.listSerial && fence == other.fence; }
    };

    enum class Status
    {
        Idle, Ready, Unsupported, MissingPipeline, AllocationFailed, DescriptorUnavailable, BudgetExceeded,
        InvalidRequest, InvalidStamp, Busy, RecordFailed, Recorded, PendingSubmit, PendingFence,
        Stale, ReadbackFailed, Published, DeviceLost
    };

    struct ReadbackView
    {
        const unsigned char* data = nullptr;
        std::size_t bytes = 0;
    };

    // The host ties the immutable PackedTexture version to recipe edits.
    // Camera edits use their own request revision and can retain that bake.
    [[nodiscard]] inline bool BuildConstants(const PackedTexture& packed, const View::Request& r,
                                              Constants& out) noexcept
    {
        constexpr double pi = 3.14159265358979323846;
        if (!r.revision || r.revision == BadFence ||
            !r.width || r.width > MaxWidth || !r.height || r.height > MaxHeight ||
            !r.samplesPerRay || r.samplesPerRay > MaxSteps ||
            (r.projection != View::Projection::Orthographic && r.projection != View::Projection::Perspective) ||
            !(std::abs(r.yawRadians) <= pi) || !(std::abs(r.pitchRadians) <= pi * .5) ||
            !packed.Version() || packed.Version() == BadFence || packed.Bytes() != UploadBytes)
            return false;
        const auto& l = packed.Layout();
        double radius = 0;
        for (unsigned a = 0; a < 3; ++a)
        {
            if (l.nodes[a] != Nodes || !(l.maximumMetres[a] >= 0.5f && l.maximumMetres[a] <= 8192.0f) ||
                l.minimumMetres[a] != -l.maximumMetres[a])
                return false;
            radius = (std::max)(radius, static_cast<double>(l.maximumMetres[a]));
        }

        // Preserve existing preview orbit semantics. Bounds are local metre
        // coordinates; fields placed in world space are not this job.
        const auto camera = View::Detail::Frame(r, radius);
        const auto pack = [](Vec3 value, double w) {
            return std::array<float,4>{static_cast<float>(value.x), static_cast<float>(value.y),
                                      static_cast<float>(value.z), static_cast<float>(w)};
        };
        out = {pack(camera.eye, r.projection == View::Projection::Orthographic ? 0.0 : 1.0 / camera.distance),
            pack(camera.right, camera.halfWidth), pack(camera.up, camera.halfHeight),
            pack(camera.forward, 8.0 * radius),
            {l.minimumMetres[0],l.minimumMetres[1],l.minimumMetres[2],0},
            {l.maximumMetres[0],l.maximumMetres[1],l.maximumMetres[2],0},
            {Nodes,Nodes,Nodes,1}, {r.width,r.height,r.samplesPerRay,0}};
        return true;
    }

    [[nodiscard]] inline Status Decode(ReadbackView read, unsigned width, unsigned height,
                                       std::uint64_t revision, View::Image& out)
    {
        if (!revision || !width || width > MaxWidth || !height || height > MaxHeight || !read.data ||
            read.bytes < std::size_t(height - 1) * ReadbackPitch + width * BytesPerPixel)
            return Status::ReadbackFailed;

        View::Image pending;
        pending.width = width;
        pending.height = height;
        pending.revision = revision;
        try { pending.pixels.resize(std::size_t(width) * height); }
        catch (...) { return Status::ReadbackFailed; }
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
            {
                std::array<std::uint16_t,4> rgba{};
                std::memcpy(rgba.data(), read.data + y * ReadbackPitch + x * BytesPerPixel, BytesPerPixel);
                if (rgba[0] > 0x7bff || rgba[1] > 0x7bff || rgba[2] > 0x7bff || rgba[3] > 0x3c00)
                    return Status::ReadbackFailed;
                auto& p = pending.pixels[y * width + x];
                p.r = static_cast<float>(FieldOpticalTexture::DecodePositiveHalf(rgba[0]));
                p.g = static_cast<float>(FieldOpticalTexture::DecodePositiveHalf(rgba[1]));
                p.b = static_cast<float>(FieldOpticalTexture::DecodePositiveHalf(rgba[2]));
                p.opacity = 1.0f - static_cast<float>(FieldOpticalTexture::DecodePositiveHalf(rgba[3]));
            }
        // GPU diagnostics counters are unavailable; do not pretend they
        // were measured. RGB is premultiplied scene-linear, for MakeDisplay.
        out = std::move(pending);
        return Status::Published;
    }

    // One reusable GPU work slot and one previously published CPU revision.
    // Front image survives stale tickets and all failures. Backend::Record
    // must report failure only before any upload bytes/commands are touched.
    template<class Backend>
    class Owner
    {
      public:
        using Config = typename Backend::Config;
        using Commands = typename Backend::Commands;

        Owner() = default;
        Owner(const Owner&) = delete;
        Owner& operator=(const Owner&) = delete;
        ~Owner()
        {
            // Never release storage still referenced by an unsubmitted list
            // or running work; the host must retire or prove abandonment.
            if (run_)
                std::terminate();
        }

        [[nodiscard]] Status Initialize(const Config& config)
        {
            return storage_ ? (Backend::Healthy(storage_) ? Status::Ready : Status::DeviceLost) :
                              Backend::Init(storage_, config);
        }

        [[nodiscard]] Status Record(Commands commands, const PackedTexture& packed, const View::Request& request,
                                    Stamp expected)
        {
            if (!storage_) return Status::Unsupported;
            if (run_) return Status::Busy;
            if (!Backend::Healthy(storage_)) return Status::DeviceLost;
            if (!expected.listSerial || expected.listSerial <= lastSerial_ || !expected.fence ||
                expected.fence == BadFence || expected.fence <= lastSubmittedFence_)
                return Status::InvalidStamp;
            Constants constants;
            if (request.revision <= lastTicket_ || !BuildConstants(packed, request, constants))
                return Status::InvalidRequest;

            const auto outcome = Backend::Record(storage_, commands, packed, constants,
                                                 residentBake_ != packed.Version(), residentBake_ == 0);
            if (outcome != Status::Recorded)
                return outcome;
            run_ = Run{request.revision, packed.Version(), expected, request.width, request.height, false};
            lastSerial_ = expected.listSerial;
            lastTicket_ = request.revision;
            return Status::Recorded;
        }

        // Only call after actual SignalFrame of this exact unique list instance.
        [[nodiscard]] bool MarkSubmitted(std::uint64_t revision, Stamp actual) noexcept
        {
            if (!Matches(revision, actual) || run_->submitted)
                return false;
            run_->submitted = true;
            lastSubmittedFence_ = actual.fence;
            return true;
        }

        // The caller proved that this exact list has been discarded without submission.
        [[nodiscard]] bool AbandonNeverSubmitted(std::uint64_t revision, Stamp abandoned) noexcept
        {
            if (!Matches(revision, abandoned) || run_->submitted)
                return false;
            run_.reset();
            return true;
        }

        // ExecuteCommandLists happened but this exact list was never
        // acknowledged with SignalFrame. Only after a proven direct-queue
        // drain and after the list cannot be submitted again. Never read
        // its output or assume the previously cached GPU bake survived.
        [[nodiscard]] bool DiscardExecutedAfterDrain(std::uint64_t revision, Stamp executed) noexcept
        {
            if (!Matches(revision, executed) || run_->submitted)
                return false;
            run_.reset();
            storage_.reset();
            residentBake_ = 0;
            return true;
        }

        [[nodiscard]] Status Poll(std::uint64_t completed, std::uint64_t desired)
        {
            if (!run_) return Status::Idle;
            if (!Backend::Healthy(storage_))
            {
                run_.reset();
                return Status::DeviceLost;
            }
            if (!run_->submitted) return Status::PendingSubmit;
            if (completed == BadFence || completed < run_->stamp.fence) return Status::PendingFence;
            const auto done = *run_;
            run_.reset();
            residentBake_ = done.bake;
            if (done.ticket != desired) return Status::Stale;
            return Decode(Backend::View(storage_), done.width, done.height, done.ticket, image_);
        }

        [[nodiscard]] bool Shutdown(std::uint64_t completed) noexcept
        {
            if (run_ && Backend::Healthy(storage_) &&
                (!run_->submitted || completed == BadFence || completed < run_->stamp.fence))
                return false;
            return ShutdownAfterGpuIdle(true);
        }

        // Terminal host hook only. true means all recorded lists either
        // retired via a successful queue drain or were irrevocably discarded,
        // so none can still reference this owner. A drain alone does not
        // retire an open, potentially still executable command list.
        [[nodiscard]] bool ShutdownAfterGpuIdle(bool noFurtherGpuReferences) noexcept
        {
            if (!noFurtherGpuReferences)
                return false;
            run_.reset();
            storage_.reset();
            residentBake_ = lastSerial_ = lastSubmittedFence_ = 0;
            return true;
        }

        [[nodiscard]] bool Busy() const noexcept { return run_.has_value(); }
        [[nodiscard]] const View::Image& Displayed() const noexcept { return image_; }

      private:
        struct Run
        {
            std::uint64_t ticket, bake;
            Stamp stamp;
            unsigned width, height;
            bool submitted;
        };
        [[nodiscard]] bool Matches(std::uint64_t ticket, Stamp stamp) const noexcept
        {
            return run_ && run_->ticket == ticket && run_->stamp == stamp;
        }
        typename Backend::Storage storage_;
        std::optional<Run> run_;
        View::Image image_;
        std::uint64_t residentBake_ = 0, lastSerial_ = 0, lastSubmittedFence_ = 0, lastTicket_ = 0;
    };
}
