#pragma once

#include "fieldsurface.h"
#include "planetpreviewgeometry.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

// Portable translation/packing step for a static, indexed planet surface.
// Camera-relative METRES are written; projection, camera orientation, triangle
// topology, GPU resources, scene transforms and scheduling are not owned here.
namespace UnifiedField::PlanetRelativeMesh
{
    struct Vertex
    {
        PlanetFrame::RenderVec3 current, previous;
    };
    static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559);
    static_assert(sizeof(Vertex) == 24 && offsetof(Vertex, previous) == 12 &&
                  std::is_standard_layout_v<Vertex> && std::is_trivially_copyable_v<Vertex>);

    // A vertex has the same planet-local position in both exposures only if
    // the static surface/revision is the same. On cuts, topology replacement
    // or missing correspondence, explicitly drop history (previous=current).
    enum class History { Matched, Reset };
    enum class Status { Ok, InvalidInput, PrecisionLoss, LimitExceeded };
    inline constexpr std::size_t MaxVertices = 65536;
    inline constexpr std::size_t MaxPackedBytes = MaxVertices * sizeof(Vertex); // 1.5 MiB logical.

    namespace Detail
    {
        inline Vec3 PreviewMetres(const FieldSurface::Vertex& vertex) noexcept
        {
            constexpr auto units=PlanetPreviewGeometry::MetresPerSceneUnit;
            const auto p=vertex.position;
            return {p.x*units,p.y*units,p.z*units};
        }

        inline bool HasStep(Vec3 metres, double step) noexcept
        {
            return PlanetFrame::FrameDetail::HasStep(metres.x, step) &&
                   PlanetFrame::FrameDetail::HasStep(metres.y, step) &&
                   PlanetFrame::FrameDetail::HasStep(metres.z, step);
        }

        inline bool Convert(Vec3 p, Vec3 centreFromCamera, double step, PlanetFrame::RenderVec3& out) noexcept
        {
            const Vec3 relative{p.x + centreFromCamera.x, p.y + centreFromCamera.y, p.z + centreFromCamera.z};
            // Leave half a requested step for the rounded vertex, with the
            // remaining headroom reserved for the metre inputs and addition.
            if (PlanetFrame::ToRenderFloat(relative, step * .5, out) != PlanetFrame::Status::Ok)
                return false;
            if (out.x == 0.f) out.x = 0.f;
            if (out.y == 0.f) out.y = 0.f;
            if (out.z == 0.f) out.z = 0.f;
            return true;
        }

        template<class LoadMetres>
        inline Status Pack(const PlanetFrame::Frame& frame, PlanetFrame::Position centre,
                           std::size_t count, LoadMetres load, double stepMetres, History history,
                           std::vector<Vertex>& output, std::size_t budget,
                           std::span<const double> individualSteps={})
        {
            if (!count || !(stepMetres > 0) || !std::isfinite(stepMetres) ||
                (history != History::Matched && history != History::Reset))
                return Status::InvalidInput;
            if (count > MaxVertices || count > budget / sizeof(Vertex)) return Status::LimitExceeded;
            if (!individualSteps.empty() && individualSteps.size()!=count) return Status::InvalidInput;
            const double inputStep = stepMetres * .125;
            if (!(inputStep > 0)) return Status::PrecisionLoss;
            PlanetFrame::Exposure offset;
            const auto status = frame.ObjectRelative(centre, centre, offset);
            if (status != PlanetFrame::Status::Ok)
                return status == PlanetFrame::Status::PrecisionLoss ? Status::PrecisionLoss : Status::InvalidInput;
            if (!HasStep(offset.current, inputStep) ||
                (history == History::Matched && !HasStep(offset.previous, inputStep)))
                return Status::PrecisionLoss;

            // Allocate at most one new logical batch and retain the previous
            // batch on every failure. budget limits the candidate payload;
            // caller-owned input and any published old buffer are separate.
            try
            {
                std::vector<Vertex> next;
                next.reserve(count);
                for (std::size_t i = 0; i < count; ++i)
                {
                    const Vec3 p = load(i);
                    if (!UnifiedField::Detail::Finite(p)) return Status::InvalidInput;
                    const double step = individualSteps.empty() ? stepMetres : individualSteps[i];
                    if (!HasStep(p, step * .125)) return Status::PrecisionLoss;
                    Vertex v{};
                    if (!Convert(p, offset.current, step, v.current)) return Status::PrecisionLoss;
                    if (history == History::Reset) v.previous = v.current;
                    else if (!Convert(p, offset.previous, step, v.previous)) return Status::PrecisionLoss;
                    next.push_back(v);
                }
                next.swap(output);
            }
            catch (const std::bad_alloc&) { return Status::LimitExceeded; }
            catch (const std::length_error&) { return Status::LimitExceeded; }
            return Status::Ok;
        }
    }

    // Vertices already share the canonical indexed ordering. Each is encoded
    // once; neighbouring chunks must supply identical canonical positions,
    // not separately rounded chunk-local sums. No index rewriting or motion
    // inference across topologically different levels takes place here.
    [[nodiscard]] inline Status Pack(const PlanetFrame::Frame& frame, PlanetFrame::Position centre,
                                     std::span<const Vec3> positionsMetres, double stepMetres, History history,
                                     std::vector<Vertex>& output, std::size_t budget = MaxPackedBytes)
    {
        return Detail::Pack(frame, centre, positionsMetres.size(), [&](std::size_t i) { return positionsMetres[i]; },
                            stepMetres, history, output, budget);
    }

    // Direct path for canonical globe vertices stored by FieldSurface in
    // centre-relative preview scene units. Never apply the scene centre twice
    // and do not materialise another planet-sized temporary position array.
    [[nodiscard]] inline Status PackPreviewVertices(const PlanetFrame::Frame& frame, PlanetFrame::Position centre,
                                                   std::span<const FieldSurface::Vertex> vertices, double stepMetres,
                                                   History history, std::vector<Vertex>& output,
                                                   std::size_t budget = MaxPackedBytes)
    {
        return Detail::Pack(frame, centre, vertices.size(), [&](std::size_t i) {
            return Detail::PreviewMetres(vertices[i]);
        }, stepMetres, history, output, budget);
    }

    // A single globe can contain centimetre-sensitive vertices near the
    // camera and distant vertices that only need a metre-scale step. Supply
    // the strictest step required by every use of each *unique* vertex in
    // both exposures. Validation can vary by vertex, but packing and the
    // vertex identity never do. This does not select a LOD or split a seam.
    [[nodiscard]] inline Status PackPreviewVertices(const PlanetFrame::Frame& frame, PlanetFrame::Position centre,
                                                   std::span<const FieldSurface::Vertex> vertices,
                                                   std::span<const double> stepsMetres,
                                                   History history, std::vector<Vertex>& output,
                                                   std::size_t budget = MaxPackedBytes)
    {
        if (stepsMetres.empty() || stepsMetres.size()!=vertices.size()) return Status::InvalidInput;
        if (vertices.size()>MaxVertices || vertices.size()>budget/sizeof(Vertex)) return Status::LimitExceeded;
        double minimum=(std::numeric_limits<double>::max)();
        for (const double step:stepsMetres)
        {
            if (!(step>0.) || !std::isfinite(step)) return Status::InvalidInput;
            minimum=(std::min)(minimum,step);
        }
        return Detail::Pack(frame, centre, vertices.size(), [&](std::size_t i) {
            return Detail::PreviewMetres(vertices[i]);
        },minimum,history,output,budget,stepsMetres);
    }
}
