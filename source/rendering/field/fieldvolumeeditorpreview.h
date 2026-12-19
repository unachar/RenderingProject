#pragma once

#include "fieldvolumepreview.h"

#include <cstdint>

namespace UnifiedField::FieldVolumeEditorPreview
{
    // Render-thread service. The UI can always fall back to its existing CPU preview.
    enum class Outcome { Pending, Ready, Fallback };
    [[nodiscard]] bool Queue(const FieldVolumePreview::Request&) noexcept;
    [[nodiscard]] Outcome Read(std::uint64_t revision, FieldVolumePreview::Image&) noexcept;

    // Call after binding the ordinary editor heap to this same frame list.
    void RecordBeforeEditorDraw() noexcept;
    // Call only following the actual successful SignalFrame of the recorded list.
    void OnFrameSubmitted(std::uint64_t fence) noexcept;
    // Do not call from a scene change. On shutdown none of the old lists can execute again.
    void ShutdownAfterGraphicsDrain(bool gpuDrained) noexcept;
}
