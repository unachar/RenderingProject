#pragma once
#include <utility>

namespace UnifiedField::PlanetPatchPublish
{
    enum class Status { Published, Retry, Stale, UploadFailed };

    // Render-thread only. stage creates and uploads a *new*, not-yet-drawn
    // entity and rolls it back on failure. A failed stage never changes active.
    // canRetire reserves capacity logically; commit, retire and discard must not
    // throw. The caller owns fence-deferred retirement of the previous mesh.
    template<class Handle, class IsCurrent, class CanRetire, class Stage, class Commit, class Retire, class Discard>
    Status Replace(Handle& active, IsCurrent current, CanRetire canRetire, Stage stage,
                   Commit commit, Retire retire, Discard discard)
    {
        if (!current())
            return Status::Stale;
        if (!canRetire(active))
            return Status::Retry;
        auto staged = stage();
        if (!staged)
            return Status::UploadFailed;
        if (!commit())
        {
            discard(std::move(*staged));
            return Status::Stale;
        }
        const Handle previous = std::exchange(active, std::move(*staged));
        retire(previous);
        return Status::Published;
    }
}
