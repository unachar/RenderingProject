#pragma once

#include "planetpatchcohort.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <new>
#include <utility>

namespace UnifiedField::PlanetWaterPatch
{
    namespace Cohort=PlanetPatchCohort;
    namespace Stream=PlanetPatchStream;

    // CPU build limits only. Work buffers inside PlanetPatch are additionally
    // bounded by its per-patch limits. No GPU residency or line-of-sight claim.
    inline constexpr std::uint32_t MaxFieldSamples=
        Cohort::TileCount*(PlanetPatch::MaxCellsPerAxis+1u)*(PlanetPatch::MaxCellsPerAxis+1u)*
        (PlanetPatch::MaxCellsPerAxis+1u)+6u*Stream::MaxBatchVertices;
    struct Budget
    {
        std::uint32_t maxCells=Stream::MaxBatchCells;
        std::uint32_t maxSamples=MaxFieldSamples;
        std::uint32_t maxVertices=Stream::MaxBatchVertices;
        std::uint32_t maxTriangles=Stream::MaxBatchTriangles;
    };

    struct Estimate
    {
        std::uint32_t candidatePatches=0; // Sea sphere is not safely outside/inside any candidate.
        std::uint32_t cells=0, cornerSamples=0, fieldSamples=0; // Upper bound including normal probes.
    };

    struct Pair
    {
        Stream::Token token{};
        Cohort::Key key{};
        Vec3 anchorMetres{};
        double cellSizeMetres=0;
        // Mathematical inward chord error for ideal interpolation of the
        // radial SDF, not a floating-point or final screen/depth error bound.
        double chordErrorMetres=0;
        Estimate preflight{};
        std::uint32_t vertices=0, triangles=0;
        // Same ordinal and local-metre origin as the borrowed opaque patch.
        // Kept separate; do not use a water triangle as source terrain.
        std::array<Stream::Patch,Cohort::TileCount> water{};
    };

    enum class Status { Ok, Stale, InvalidInput, MismatchedTerrain, LimitExceeded, InvalidSurface };

    namespace Detail
    {
        [[nodiscard]] inline bool Same(PlanetField::Index3 a,PlanetField::Index3 b) noexcept
        {
            return a.x==b.x && a.y==b.y && a.z==b.z;
        }

        [[nodiscard]] inline bool Same(Vec3 a,Vec3 b) noexcept
        {
            return a.x==b.x && a.y==b.y && a.z==b.z;
        }

        [[nodiscard]] inline Vec3 Origin(PlanetField::Index3 key,double width) noexcept
        {
            return {key.x*width,key.y*width,key.z*width};
        }

        [[nodiscard]] inline bool SurfaceReady(const Stream::Patch& p,std::uint32_t verticesLeft,
                                               std::uint32_t trianglesLeft) noexcept
        {
            const auto& m=p.result.mesh;
            if(p.status==PlanetPatch::Status::CulledInside || p.status==PlanetPatch::Status::CulledOutside)
                return m.vertices.empty() && m.indices.empty();
            if(p.status!=PlanetPatch::Status::Ok || m.indices.size()%3u || m.vertices.empty()!=m.indices.empty())
                return false;
            if(m.vertices.size()>verticesLeft || m.indices.size()/3u>trianglesLeft)
                return false;
            for(const auto& vertex:m.vertices)
                if(!FieldSurface::detail::finite(vertex.position) || !FieldSurface::detail::finite(vertex.normal))
                    return false;
            for(const auto index:m.indices)
                if(index>=m.vertices.size())
                    return false;
            return true;
        }

        [[nodiscard]] inline double ChordError(double radius,double cellSize) noexcept
        {
            // At a linear iso-point p = sum(w_i v_i), sum(w_i ||v_i||) = R.
            // Convexity gives ||p|| <= R, and Jensen + total coordinate variance
            // gives ||p||² >= R² - 3 h²/4 for a cell of edge h. Use the
            // rationalized difference to avoid cancellation at planet scale.
            const double relative=cellSize/radius;
            const double variance=0.75*relative*relative;
            return (radius*variance)/(1.0+std::sqrt(1.0-variance));
        }
    }

    // Call within the existing terrain-cohort work transaction (a new staged
    // pair can replace the previous pair after both outputs succeed). Caller
    // must supply the actual completed terrain batch from this planet/settings;
    // a finite mesh by itself cannot prove its original radius or sampler.
    // All failure paths preserve out. A matched, entirely empty patch set is
    // valid and can replace obsolete water. This neither spawns a worker nor
    // publishes anything, and it deliberately does NOT remove water under dry
    // land; the eventual opaque terrain depth performs that occlusion.
    [[nodiscard]] inline Status Build(const PlanetField::Planet& planet,const Cohort::Settings& settings,
                                      Cohort::Key key,Stream::Token expected,const Stream::Batch& terrain,
                                      const Budget& budget,Pair& out)
    {
        if(!expected.owner || !expected.revision || terrain.token!=expected)
            return Status::Stale;
        if(terrain.asteroid || terrain.patches.size()!=Cohort::TileCount)
            return Status::MismatchedTerrain;
        if(budget.maxCells>Stream::MaxBatchCells || budget.maxSamples>MaxFieldSamples ||
           budget.maxVertices>Stream::MaxBatchVertices || budget.maxTriangles>Stream::MaxBatchTriangles)
            return Status::LimitExceeded;
        Stream::Request request;
        const auto setup=Cohort::MakeRequest(planet,settings,key,request);
        if(setup==Cohort::Status::AllocationFailed)
            return Status::LimitExceeded;
        if(setup!=Cohort::Status::Ok)
            return Status::InvalidInput;
        const auto cells=settings.cellsPerAxis;
        const double step=std::ldexp(settings.finestSpacing,static_cast<int>(key.lod));
        // This small shell preview never approximates a body with grid cells
        // whose variance could be comparable to the radius squared.
        if(!(step/planet.radius<=0.25))
            return Status::InvalidInput;
        const double width=step*cells;
        const auto anchor=Detail::Origin(key.centre,width);
        const PlanetField::Planet sea{planet.radius,0.0,planet.seed,0};
        Pair candidate;
        candidate.token=expected;
        candidate.key=key;
        candidate.anchorMetres=anchor;
        candidate.cellSizeMetres=step;
        candidate.chordErrorMetres=Detail::ChordError(planet.radius,step);
        if(!std::isfinite(candidate.chordErrorMetres))
            return Status::InvalidInput;

        // A normal worker batch has a single shared budget, not a separate
        // allowance for each patch. Recheck cheap structural invariants
        // before preparing a second mesh paired with the terrain.
        auto landVerticesLeft=Stream::MaxBatchVertices;
        auto landTrianglesLeft=Stream::MaxBatchTriangles;
        for(unsigned n=0;n<Cohort::TileCount;++n)
        {
            const auto chunk=request.chunks[n];
            const auto origin=Detail::Origin(chunk,width);
            const auto& land=terrain.patches[n];
            if(!Detail::Same(chunk,land.chunk) || !Detail::Same(origin,land.result.origin) ||
               !Detail::SurfaceReady(land,landVerticesLeft,landTrianglesLeft))
                return Status::MismatchedTerrain;
            landVerticesLeft-=static_cast<std::uint32_t>(land.result.mesh.vertices.size());
            landTrianglesLeft-=static_cast<std::uint32_t>(land.result.mesh.indices.size()/3u);
            auto& w=candidate.water[n];
            w.chunk=chunk;
            w.result.origin=origin;
            w.status=PlanetPatch::Detail::Classify(origin,{origin.x+width,origin.y+width,origin.z+width},sea);
            if(w.status==PlanetPatch::Status::Ok)
                ++candidate.preflight.candidatePatches;
        }

        const auto side=cells+1;
        auto& estimate=candidate.preflight;
        estimate.cells=estimate.candidatePatches*cells*cells*cells;
        estimate.cornerSamples=estimate.candidatePatches*side*side*side;
        estimate.fieldSamples=estimate.candidatePatches!=0
            ? estimate.cornerSamples+6u*budget.maxVertices : 0;
        if(estimate.cells>budget.maxCells || estimate.fieldSamples>budget.maxSamples ||
           (estimate.candidatePatches!=0 && (!budget.maxVertices || !budget.maxTriangles)))
            return Status::LimitExceeded;

        const auto zeroElevation=[](Vec3,std::uint32_t) { return PlanetField::Elevation{0.0,0}; };
        try
        {
            for(auto& w:candidate.water)
            {
                if(w.status!=PlanetPatch::Status::Ok)
                    continue;
                auto patch=request.patch;
                patch.chunk=w.chunk;
                const auto remainingVertices=budget.maxVertices-candidate.vertices;
                const auto remainingTriangles=budget.maxTriangles-candidate.triangles;
                patch.maxSamples=side*side*side+6u*remainingVertices;
                const auto status=PlanetPatch::Build(sea,patch,zeroElevation,w.result,
                    {cells*cells*cells,remainingVertices,remainingTriangles});
                if(status==PlanetPatch::Status::LimitExceeded)
                    return Status::LimitExceeded;
                // Replaying the canonical chunk layout must match the preflight
                // classification and the land's chunk origin exactly.
                const auto origin=Detail::Origin(w.chunk,width);
                if(status!=PlanetPatch::Status::Ok || !Detail::Same(w.result.origin,origin))
                    return Status::InvalidSurface;
                candidate.vertices+=static_cast<std::uint32_t>(w.result.mesh.vertices.size());
                candidate.triangles+=static_cast<std::uint32_t>(w.result.mesh.indices.size()/3);
            }
        }
        catch(const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }
        out=std::move(candidate);
        return Status::Ok;
    }
}
