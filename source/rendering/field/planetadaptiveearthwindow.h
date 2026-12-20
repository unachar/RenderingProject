#pragma once

#include "planetadaptiveopen.h"
#include "planetpreviewgeometry.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

namespace UnifiedField::PlanetAdaptiveEarthWindow
{
    inline constexpr char Name[]="Earth Terrain (Fixed 2:1 LOD)";
    enum class Orientation { PositiveY, NegativeZ };
    namespace Open=PlanetAdaptiveOpen;
    namespace Cut=PlanetAdaptiveCut;
    namespace Surface=PlanetAdaptiveSurface;
    namespace Geometry=PlanetPreviewGeometry;

    // Static authoring geometry, not the active planet's placement. The
    // sea-level datum of the selected axial window is local scene (0,0,0),
    // with +Y outward and 4096m/unit. The caller applies placement only once.
    // All four lateral boundaries remain open; there are no skirts or caps.
    inline constexpr std::uint32_t MaxTriangles=32768; // 4.5 MiB at 3 × 48 bytes per triangle.
    inline constexpr std::uint32_t MaxVertices=32768;
    inline constexpr std::uint32_t MaxFieldCallsPerSide=65536;

    namespace Detail { struct Access; }
    class Prepared
    {
        Open::Contract contract;
        Orientation orientation=Orientation::PositiveY;
        friend struct Detail::Access;
    };

    namespace Detail
    {
        using Point=std::array<double,3>;
        struct Access
        {
            static auto& Contract(Prepared& p) noexcept {return p.contract;}
            static const auto& Contract(const Prepared& p) noexcept {return p.contract;}
            static Orientation Get(const Prepared& p) noexcept {return p.orientation;}
            static void Set(Prepared& p,Orientation v) noexcept {p.orientation=v;}
        };

        inline constexpr std::uint64_t RecipeRevision=1; // Constant recipe and field within this builder.
        inline constexpr double FinestMetres=1024.0;
        // Nearest coarse radial grid point to the shared sea-level datum.
        inline constexpr std::int64_t CentreCell=2*static_cast<std::int64_t>(
            Geometry::EarthSurfaceWindow.radius/(2.0*FinestMetres)+0.5);
        inline constexpr std::int64_t VerticalHalfCells=10;
        inline bool Valid(Orientation o) noexcept {return o==Orientation::PositiveY||o==Orientation::NegativeZ;}

        inline double Sample(Vec3 p)
        {
            const auto s=Geometry::EarthSurfaceWindow.SampleAt(p,[](Vec3 direction,std::uint32_t seed){
                return PlanetField::Elevation{PlanetRelief::EarthLike(direction,seed),0u};
            });
            return s.IsValid()?s.value:std::numeric_limits<double>::quiet_NaN();
        }

        inline FieldSurface::Vec3 Upright(FieldSurface::Vec3 v,bool flip) noexcept
        {
            return flip?FieldSurface::Vec3{v.x,-v.z,v.y}:v; // Right-handed -Z to +Y.
        }

        inline Point Key(FieldSurface::Vec3 v) noexcept {return {v.x,v.y,v.z};}

        inline Open::Status ConvertPair(const Open::PairResult& pair,Orientation orientation,FieldSurface::Mesh& out)
        {
            const bool flip=orientation==Orientation::NegativeZ;
            const unsigned splitAxis=flip?1u:0u;
            const auto& low=pair.low.mesh;
            const auto& high=pair.high.mesh;
            const auto a=low.indices.size(),b=high.indices.size();
            if (!a||!b||a%3u||b%3u||
                pair.low.origin.x!=pair.high.origin.x||pair.low.origin.y!=pair.high.origin.y||
                pair.low.origin.z!=pair.high.origin.z)
                return Open::Status::InvalidSample;
            if (a>3u*MaxTriangles||b>3u*MaxTriangles-a||low.vertices.size()>MaxVertices||
                high.vertices.size()>MaxVertices-low.vertices.size())
                return Open::Status::LimitExceeded;

            try
            {
                FieldSurface::Mesh next;
                next.vertices.reserve(low.vertices.size()+high.vertices.size());
                next.indices.reserve(a+b);
                std::map<Point,std::uint32_t> unmatched;
                const auto radius=Geometry::EarthSurfaceWindow.radius;
                const auto origin=pair.low.origin;
                // Rebase in double before applying artist/editor scale. Never
                // reduce absolute globe coordinates to float for this mesh.
                const FieldSurface::Vec3 anchor{origin.x,origin.y-(flip?0.0:radius),
                                                origin.z+(flip?radius:0.0)};
                const auto append=[&](const FieldSurface::Vertex& source)
                {
                    const auto p=source.position;
                    const auto q=Upright({anchor.x+p.x,anchor.y+p.y,anchor.z+p.z},flip);
                    constexpr double unit=Geometry::MetresPerSceneUnit;
                    next.vertices.push_back({{q.x/unit,q.y/unit,q.z/unit},Upright(source.normal,flip)});
                };

                for (const auto& v:low.vertices)
                {
                    const auto key=Key(v.position);
                    if (key[splitAxis]==0.0 && !unmatched.emplace(key,static_cast<std::uint32_t>(next.vertices.size())).second)
                        return Open::Status::AmbiguousSeam;
                    append(v);
                }
                for (const auto i:low.indices)
                {
                    if (i>=low.vertices.size()) return Open::Status::InvalidSample;
                    next.indices.push_back(i);
                }

                if (unmatched.empty()) return Open::Status::InterfaceMismatch;
                std::vector<std::uint32_t> remap;
                remap.reserve(high.vertices.size());
                for (const auto& v:high.vertices)
                {
                    const auto key=Key(v.position);
                    if (key[splitAxis]==0.0)
                    {
                        // Accept has already verified canonical lattice keys,
                        // bitwise positions and normals. Its seam is one-to-one;
                        // exact local coordinates identify those same vertices.
                        const auto match=unmatched.find(key);
                        if (match==unmatched.end()||Key(low.vertices[match->second].normal)!=Key(v.normal))
                            return Open::Status::InterfaceMismatch;
                        remap.push_back(match->second);
                        unmatched.erase(match);
                    }
                    else
                    {
                        remap.push_back(static_cast<std::uint32_t>(next.vertices.size()));
                        append(v);
                    }
                }
                if (!unmatched.empty()) return Open::Status::InterfaceMismatch;
                for (const auto i:high.indices)
                {
                    if (i>=remap.size()) return Open::Status::InvalidSample;
                    next.indices.push_back(remap[i]);
                }
                out=std::move(next);
                return Open::Status::Ok;
            }
            catch(const std::bad_alloc&) {return Open::Status::LimitExceeded;}
            catch(const std::length_error&) {return Open::Status::LimitExceeded;}
        }
    }

    [[nodiscard]] inline Open::Status Prepare(Orientation orientation,Prepared& out,Cut::Limits limits={})
    {
        if (!Detail::Valid(orientation)) return Open::Status::InvalidContract;
        const bool flip=orientation==Orientation::NegativeZ;
        // 40.96 x 24.576 km tangent window. The 20.48 km radial box encloses
        // this whole preset's relief shell. Only the selected high-side strip
        // is refined from 2048m to 1024m; both sides keep the global lattice.
        constexpr auto Near=Detail::CentreCell-Detail::VerticalHalfCells;
        constexpr auto Far=Detail::CentreCell+Detail::VerticalHalfCells;
        Open::PairRequest r{};
        r.bounds={flip?Cut::Index3{-12,-20,-Far}:Cut::Index3{-20,Near,-12},
                  flip?Cut::Index3{12,20,-Near}:Cut::Index3{20,Far,12},{},1u,0u};
        r.axis=flip?1u:0u;
        r.anchor=flip?Cut::Index3{0,0,-Detail::CentreCell}:Cut::Index3{0,Detail::CentreCell,0};
        r.lattice={Detail::FinestMetres};
        r.cutRevision=Detail::RecipeRevision;
        r.fieldRevision=Detail::RecipeRevision;
        r.solidBottomFace=PlanetTransition::FaceBit(flip?2u:1u,flip?1u:0u);
        Cut::Focus focus{r.bounds.min,r.bounds.max,0u};
        Cut::Detail::SetAxis(focus.min,r.axis,0);
        Cut::Detail::SetAxis(focus.max,r.axis,8);
        Cut::Detail::SetAxis(focus.max,flip?0u:2u,4);
        Cut::Result cut;
        const auto planned=Cut::Build(r.bounds,&focus,1,cut,limits);
        if (planned!=Cut::Status::Ok)
            return planned==Cut::Status::LimitExceeded?Open::Status::LimitExceeded:Open::Status::InvalidCut;

        try
        {
            std::array<std::vector<Cut::Leaf>,2> sides;
            for (const auto& cell:cut.cells)
                sides[Cut::Detail::Axis(cell.origin,r.axis)<r.split?0u:1u].push_back({cell.origin,cell.lod});
            Prepared next;
            Detail::Access::Set(next,orientation);
            const auto ready=Open::Prepare(r,sides[0].data(),sides[0].size(),sides[1].data(),sides[1].size(),
                                            Detail::Access::Contract(next),limits);
            if (ready!=Open::Status::Ok) return ready;
            out=std::move(next);
            return Open::Status::Ok;
        }
        catch(const std::bad_alloc&) {return Open::Status::LimitExceeded;}
        catch(const std::length_error&) {return Open::Status::LimitExceeded;}
    }

    [[nodiscard]] inline Open::Status Build(const Prepared& plan,FieldSurface::Mesh& out,Surface::Limits limits={})
    {
        const auto& contract=Detail::Access::Contract(plan);
        limits.maxFieldCalls=(std::min)(limits.maxFieldCalls,MaxFieldCallsPerSide);
        limits.maxTriangles=(std::min)(limits.maxTriangles,MaxTriangles/2u);
        limits.maxVertices=(std::min)(limits.maxVertices,MaxVertices/2u);
        Open::SideResult low,high;
        const auto a=Open::ExtractSide(contract,Open::Side::Low,Detail::RecipeRevision,Detail::Sample,low,limits);
        if (a!=Open::Status::Ok) return a;
        const auto b=Open::ExtractSide(contract,Open::Side::High,Detail::RecipeRevision,Detail::Sample,high,limits);
        if (b!=Open::Status::Ok) return b;
        Open::PairResult pair;
        const auto accepted=Open::Accept(contract,std::move(low),std::move(high),pair);
        if (accepted!=Open::Status::Ok) return accepted;
        return Detail::ConvertPair(pair,Detail::Access::Get(plan),out);
    }

    [[nodiscard]] inline FieldSurface::Status Build(FieldSurface::Mesh& out,
                                                    Orientation orientation=Orientation::PositiveY)
    {
        Prepared plan;
        auto status=Prepare(orientation,plan);
        if (status==Open::Status::Ok) status=Build(plan,out);
        switch(status)
        {
        case Open::Status::Ok: return FieldSurface::Status::Ok;
        case Open::Status::LimitExceeded: return FieldSurface::Status::LimitExceeded;
        case Open::Status::InvalidContract:
        case Open::Status::InvalidCut: return FieldSurface::Status::InvalidGrid;
        default: return FieldSurface::Status::InvalidSample;
        }
    }
}
