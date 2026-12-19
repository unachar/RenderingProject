#include "pch.h"
#include "fieldvolumeeditorpreview.h"
#include "fieldopticalpreviewd3d12.h"
#include "envflags.h"
#include "frameconstants.h"
#include "gpumemorybudget.h"
#include "graphicsdevice.h"

#include <chrono>
#include <future>
#include <limits>
#include <memory>
#include <optional>

namespace UnifiedField::FieldVolumeEditorPreview
{
    namespace Native = FieldOpticalPreviewD3D12;
    namespace Job = FieldOpticalPreviewJob;
    namespace View = FieldVolumePreview;
    namespace Texture = FieldOpticalTexture;
    namespace Asset = FieldVolumeAsset;
    namespace EmptyMask = FieldOpticalEmptyMask;

    namespace
    {
        bool SparseRequested() noexcept
        {
            static const bool enabled=ReadEnvironmentFlagOnce("DX12_UNIFIED_FIELD_VOLUME_PREVIEW_SPARSE");
            return enabled;
        }

        struct Key
        {
            std::uint32_t seed = 0;
            Vec3 radius{};
            double emission = 0;
            bool operator==(const Key& b) const noexcept
            {
                return seed == b.seed && radius.x == b.radius.x && radius.y == b.radius.y &&
                       radius.z == b.radius.z && emission == b.emission;
            }
        };

        Key KeyOf(const View::Request& r) noexcept { return {r.seed, r.halfExtentMetres, r.emissionIntensity}; }

        struct Baked
        {
            Key key;
            std::uint64_t requestRevision = 0;
            Texture::Status status = Texture::Status::InvalidRequest;
            Texture::PackedTexture volume;
            EmptyMask::Sealed sparseVolume;
        };

        struct Service
        {
            Native::Owner owner;
            std::future<Baked> worker;
            std::optional<Baked> cached;
            std::optional<View::Request> desired;
            std::uint64_t serial = 0, nativeRevision = 0, failed = 0, published = 0;
            Job::Stamp recorded{};
            bool initialized = false, attemptedInit = false, submissionMismatch = false, trySparse = false;

            bool Initialize() noexcept
            {
                if (attemptedInit) return initialized;
                attemptedInit = true;
                const auto& mem = GpuMemoryBudget::Stats;
                if (!mem.Valid || mem.Target <= mem.Usage) return false;
                Microsoft::WRL::ComPtr<ID3DBlob> bytecode;
                if (FAILED(D3DReadFileToBlob(L"shader/hlsl/build/UnifiedFieldOpticalFroxelPreviewCS.Preview.cso",
                                             &bytecode)) || !bytecode || !bytecode->GetBufferSize())
                    return false;
                Microsoft::WRL::ComPtr<ID3DBlob> sparseBytecode;
                trySparse = SparseRequested() &&
                    !FAILED(D3DReadFileToBlob(L"shader/hlsl/build/UnifiedFieldOpticalFroxelPreviewSparseCS.SparseV1.cso",
                                             &sparseBytecode)) && sparseBytecode && sparseBytecode->GetBufferSize();
                try
                {
                    Native::Config config{GraphicsDevice::GetDevice(), FrameConstants::GetCbvHeap(),
                        {bytecode->GetBufferPointer(), bytecode->GetBufferSize()}, mem.Target - mem.Usage};
                    if (trySparse)
                        config.sparseShader={sparseBytecode->GetBufferPointer(),sparseBytecode->GetBufferSize()};
                    initialized = owner.Initialize(config) == Job::Status::Ready;
                }
                catch (...) { initialized = false; }
                return initialized;
            }

            void Poll()
            {
                const auto status = owner.Poll(GraphicsDevice::GetCompletedFence(), desired ? desired->revision : 0);
                if (status == Job::Status::Published) published = owner.Displayed().revision;
                else if (status == Job::Status::ReadbackFailed || status == Job::Status::DeviceLost)
                    failed = nativeRevision;
                if (!owner.Busy())
                {
                    nativeRevision = 0;
                    recorded = {};
                }
            }

            void Render()
            {
                // This hook is once per new list. A previous Sparse-opt-in
                // list without SignalFrame must not borrow a later frame's
                // recycled list pointer or still-predicted fence.
                if (trySparse && recorded.listSerial)
                    submissionMismatch=true;
                Poll();
                if (!desired || desired->revision == failed || desired->revision == published)
                    return;
                const auto request = *desired;
                if (submissionMismatch)
                {
                    failed = request.revision;
                    return;
                }
                if (!Initialize())
                {
                    failed = request.revision;
                    return;
                }

                if (worker.valid() && worker.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
                {
                    auto result = worker.get();
                    if (result.status == Texture::Status::Ok)
                        cached = std::move(result);
                    else if (result.requestRevision == request.revision)
                    {
                        failed = request.revision;
                        return;
                    }
                }
                const auto key = KeyOf(request);
                if ((!cached || !(cached->key == key)) && !worker.valid())
                {
                    worker = std::async(std::launch::async, [key, revision = request.revision, sparse = trySparse] {
                        Baked baked;
                        baked.key = key;
                        baked.requestRevision = revision;
                        const Asset::Recipe recipe{key.seed, key.radius, key.emission};
                        baked.status = Texture::BakeNebula(recipe, {Job::Nodes, Job::Nodes, Job::Nodes}, revision,
                                                          baked.volume);
                        if (sparse && baked.status==Texture::Status::Ok)
                        {
                            baked.sparseVolume=EmptyMask::Seal(std::move(baked.volume));
                            if (!baked.sparseVolume && baked.volume.Texels().empty())
                                baked.status=Texture::Status::LimitExceeded;
                        }
                        return baked;
                    });
                    return;
                }
                if (owner.Busy() || !cached || !(cached->key == key))
                    return;
                const auto pending = GraphicsDevice::GetPendingSubmissionFence();
                if (serial >= (std::numeric_limits<std::uint64_t>::max)() - 1u || !pending || pending == Job::BadFence)
                {
                    failed = request.revision;
                    return;
                }
                const Job::Stamp stamp{++serial, pending};
                const auto list=GraphicsDevice::GetCommandList();
                const auto status=cached->sparseVolume ? owner.Record(list,cached->sparseVolume,request,stamp) :
                    owner.Record(list,cached->volume,request,stamp);
                if (status == Job::Status::Recorded)
                {
                    nativeRevision = request.revision;
                    recorded = stamp;
                }
                else
                    failed = request.revision;
            }
        };

        std::unique_ptr<Service> service;

        bool Requested() noexcept
        {
            static const bool enabled = ReadEnvironmentFlagOnce("DX12_UNIFIED_FIELD_VOLUME_PREVIEW");
            return enabled;
        }
    }

    bool Queue(const View::Request& request) noexcept
    {
        if (!Requested() || !request.revision || request.revision == Job::BadFence) return false;
        try
        {
            if (!service) service = std::make_unique<Service>();
            service->desired = request;
            return true;
        }
        catch (...) { return false; }
    }

    Outcome Read(std::uint64_t revision, View::Image& out) noexcept
    {
        if (!service || !service->desired || service->desired->revision != revision || revision == service->failed)
            return Outcome::Fallback;
        if (revision != service->published) return Outcome::Pending;
        try
        {
            auto ready = service->owner.Displayed();
            out = std::move(ready);
            return Outcome::Ready;
        }
        catch (...) { return Outcome::Fallback; }
    }

    void RecordBeforeEditorDraw() noexcept
    {
        if (!service) return;
        try { service->Render(); }
        catch (...) { if (service->desired) service->failed = service->desired->revision; }
    }

    void OnFrameSubmitted(std::uint64_t fence) noexcept
    {
        if (service && service->recorded.listSerial && (!service->trySparse || !service->submissionMismatch))
        {
            const Job::Stamp stamp{service->recorded.listSerial, fence};
            if (service->owner.MarkSubmitted(service->nativeRevision, stamp))
                service->recorded = {};
            else
            {
                service->submissionMismatch = true;
                service->failed = service->nativeRevision;
            }
        }
    }

    void ShutdownAfterGraphicsDrain(bool gpuDrained) noexcept
    {
        if (!service) return;
        // Native code must not lose COM resources still referenced by a
        // failed/unconfirmed queue. In that exceptional case keep this
        // single bounded service alive until process exit.
        if (!service->owner.ShutdownAfterGpuIdle(gpuDrained || GraphicsDevice::IsDeviceRemoved()))
            (void)service.release();
        else
            service.reset();
    }
}
