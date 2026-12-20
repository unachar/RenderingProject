#include "pch.h"
#include "fieldmesheditorbake.h"
#include "envflags.h"
#include "graphicsdevice.h"

namespace UnifiedField::FieldMeshEditorBake
{
    namespace
    {
        struct Driver
        {
            FieldMeshBake::NativeBackend& backend;
            FieldMeshGpuPipeline::Cache cache;
            bool attempted=false;
            explicit Driver(FieldMeshBake::NativeBackend& native) noexcept : backend(native) {}
            ID3D12GraphicsCommandList* List() const noexcept { return GraphicsDevice::GetCommandList(); }
            FieldMeshGpuPipeline::Cache& Cache() noexcept { return cache; }
            std::uint64_t Pending() const noexcept { return GraphicsDevice::GetPendingSubmissionFence(); }
            std::uint64_t Completed() const noexcept { return GraphicsDevice::GetCompletedFence(); }
            bool Healthy() const noexcept { return backend.Healthy(); }
            FieldMeshGpuStorage::Limits Limits() const noexcept { return {16u*1024u*1024u,0,0}; }
            void EnsureCache() noexcept
            {
                if (attempted)
                    return;
                attempted=true;
                (void)cache.Initialize(backend.Device());
            }
        };

        struct NativeHost
        {
            FieldMeshBake::NativeBackend backend;
            Driver driver{backend};
            FieldMeshBake::FieldMeshBakeService service{backend};
            Detail::Host<FieldMeshBake::FieldMeshBakeService,Driver> host{service,driver};
        };

        std::unique_ptr<NativeHost> instance;
    }

    bool Enabled() noexcept
    {
        static const bool enabled=ReadEnvironmentFlagOnce("DX12_UNIFIED_FIELD_GPU_BAKE");
        return enabled;
    }

    bool Queue(const FieldRecipes::Recipe& recipe,std::uint64_t& revision) noexcept
    {
        if (!Enabled() || !GraphicsDevice::GetDevice())
            return false;
        try
        {
            if (!instance)
                instance=std::make_unique<NativeHost>();
            return instance->host.Queue(recipe,revision);
        }
        catch (...) { return false; }
    }

    Outcome Read(std::uint64_t revision,FieldSurface::Mesh& out) noexcept
    {
        return instance?instance->host.Read(revision,out):Outcome::Failed;
    }

    void Cancel(std::uint64_t revision) noexcept
    {
        if (instance)
            instance->host.Cancel(revision);
    }

    void RecordBeforeEditorDraw() noexcept
    {
        if (instance)
            instance->host.RecordBeforeEditorDraw();
    }

    void OnFrameExecuted() noexcept
    {
        if (instance)
            instance->host.OnFrameExecuted();
    }

    void OnFrameSubmitted(std::uint64_t actualFence) noexcept
    {
        if (instance)
            instance->host.OnFrameSubmitted(actualFence);
    }

    void ShutdownAfterGraphicsDrain(bool gpuDrained) noexcept
    {
        if (!instance)
            return;
        if (instance->host.ShutdownAfterGraphicsDrain(gpuDrained))
            instance.reset();
        else
            (void)instance.release(); // A single quarantined slot may still be referenced by the GPU.
    }
}
