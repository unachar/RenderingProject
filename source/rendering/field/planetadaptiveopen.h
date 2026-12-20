#pragma once

#pragma push_macro("interface")
#undef interface

#include "planetadaptivecut.h"
#include "planetadaptivesurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <stdexcept>
#include <utility>
#include <vector>

// Reference for a pair of independently sampled open CPU boxes, not a runtime
// publisher. One entire face is shared. By default all exterior faces are
// strictly air; finite ground windows can opt into one solid bottom and clip
// at the four lateral exterior faces (no claim of neighbours there).
namespace UnifiedField::PlanetAdaptiveOpen
{
    namespace Adaptive = PlanetAdaptiveSurface;
    namespace Cut = PlanetAdaptiveCut;
    using PlanetField::Index3;
    using Adaptive::Detail::Equal;
    using Adaptive::Detail::Before;
    using Adaptive::Detail::SupportBefore;
    using Adaptive::Detail::Axis;

    enum class Side : unsigned { Low, High };
    enum class Status {
        Ok, InvalidContract, InvalidCut, InvalidSample, BoundaryNotOutside,
        AmbiguousSeam, RevisionMismatch, InterfaceMismatch, LimitExceeded, SolidBoundaryNotInside
    };

    struct PairRequest
    {
        Cut::Request bounds;        // Union box; split must not cut any leaf.
        unsigned axis = 0;
        std::int64_t split = 0;
        Index3 anchor{};            // Shared output anchor on the split face.
        PlanetField::Lattice lattice{};
        double normalStepMetres = 0.0;
        std::uint64_t cutRevision = 0;
        std::uint64_t fieldRevision = 0;
        // A single exterior plane on an axis other than the split axis.
        // Opposite is air, four lateral outer planes are clipped, not stitched.
        std::uint8_t solidBottomFace = 0;
    };

    namespace Detail
    {
        using Adaptive::Detail::Support;
        using Adaptive::Detail::OpenNode;
        using Adaptive::Detail::OpenEdge;
        using Adaptive::Detail::OpenVertex;

        struct Face
        {
            std::array<Index3,3> points;
            int winding;
        };

        inline bool FaceBefore(const Face& a,const Face& b) noexcept
        {
            return std::lexicographical_compare(a.points.begin(),a.points.end(),b.points.begin(),b.points.end(),Before);
        }

        inline bool SameKeys(const Face& a,const Face& b) noexcept
        {
            return std::equal(a.points.begin(),a.points.end(),b.points.begin(),Equal);
        }

        inline bool SupportEqual(const Support& a,const Support& b) noexcept
        {
            return Equal(a.a,b.a) && Equal(a.b,b.b);
        }

        inline bool EdgeBefore(const OpenEdge& a,const OpenEdge& b) noexcept
        {
            return SupportEqual(a.a,b.a) ? SupportBefore(a.b,b.b) : SupportBefore(a.a,b.a);
        }

        inline bool SameBits(double a,double b) noexcept
        {
            return std::memcmp(&a,&b,sizeof(double))==0;
        }

        inline bool SameVector(FieldSurface::Vec3 a,FieldSurface::Vec3 b) noexcept
        {
            return SameBits(a.x,b.x) && SameBits(a.y,b.y) && SameBits(a.z,b.z);
        }

        struct Shared
        {
            static constexpr std::uint32_t MaxFaces = 16384;
            PairRequest request;
            std::array<Adaptive::Request,2> boxes;
            std::array<std::vector<PlanetTransition::Cell>,2> cells;
            std::vector<Face> faces; // Verified oriented support from the low side.
        };

        struct Access;

        inline Status SideFaces(const PairRequest& request,const std::vector<PlanetTransition::Cell>& cells,
                                std::vector<Face>& faces)
        {
            constexpr unsigned outward[][3]={{1,2,3},{0,3,2},{0,1,3},{0,2,1}};
            std::array<PlanetTransition::Tetrahedron,PlanetTransition::MaxTetrahedra> pending{};
            for (const auto& cell:cells)
            {
                const auto lo=Axis(cell.origin,request.axis);
                const auto hi=lo+(std::int64_t{1}<<cell.lod);
                if (lo!=request.split && hi!=request.split)
                    continue;
                std::size_t n=0;
                if (PlanetTransition::Build(cell,pending.data(),pending.size(),n)!=PlanetTransition::Status::Ok)
                    return Status::InvalidCut;
                for (std::size_t i=0;i!=n;++i)
                    for (const auto& side:outward)
                    {
                        const auto& t=pending[i];
                        std::array<Index3,3> p{t[side[0]],t[side[1]],t[side[2]]};
                        if (Axis(p[0],request.axis)!=request.split || Axis(p[1],request.axis)!=request.split ||
                            Axis(p[2],request.axis)!=request.split)
                            continue;
                        if (faces.size()>=Shared::MaxFaces)
                            return Status::LimitExceeded;
                        const unsigned inversion=Before(p[1],p[0])+Before(p[2],p[0])+Before(p[2],p[1]);
                        std::sort(p.begin(),p.end(),Before);
                        faces.push_back({p,inversion&1u?-1:1});
                    }
            }
            if (faces.empty())
                return Status::InvalidCut;
            std::sort(faces.begin(),faces.end(),FaceBefore);
            if (std::adjacent_find(faces.begin(),faces.end(),SameKeys)!=faces.end())
                return Status::InvalidCut;
            return Status::Ok;
        }

        inline constexpr std::uint8_t AllFaces = 0x3f;
        inline std::uint8_t Opposite(std::uint8_t face) noexcept
        {
            return static_cast<std::uint8_t>(((face & 0x15u) << 1u) | ((face & 0x2au) >> 1u));
        }

        inline Status Translate(Adaptive::Status status)
        {
            switch (status)
            {
            case Adaptive::Status::Ok: return Status::Ok;
            case Adaptive::Status::InvalidCut: return Status::InvalidCut;
            case Adaptive::Status::InvalidSample: return Status::InvalidSample;
            case Adaptive::Status::BoundaryNotOutside: return Status::BoundaryNotOutside;
            case Adaptive::Status::SolidBoundaryNotInside: return Status::SolidBoundaryNotInside;
            case Adaptive::Status::NonManifoldEdge: return Status::AmbiguousSeam;
            case Adaptive::Status::LimitExceeded: return Status::LimitExceeded;
            }
            return Status::InvalidCut;
        }

        inline void SortContents(Adaptive::Detail::OpenBoundary& seam)
        {
            std::sort(seam.nodes.begin(),seam.nodes.end(),[](const OpenNode& a,const OpenNode& b){
                return Before(a.index,b.index);
            });
            std::sort(seam.vertices.begin(),seam.vertices.end(),[](const OpenVertex& a,const OpenVertex& b){
                return SupportBefore(a.key,b.key);
            });
            std::sort(seam.edges.begin(),seam.edges.end(),EdgeBefore);
        }

        inline bool Unambiguous(const Shared& shared,const Adaptive::Detail::OpenBoundary& seam)
        {
            for (const auto& f:shared.faces)
            {
                unsigned zeros=0;
                for (const auto& point:f.points)
                {
                    const auto i=std::lower_bound(seam.nodes.begin(),seam.nodes.end(),point,
                        [](const OpenNode& a,Index3 b){return Before(a.index,b);});
                    if (i==seam.nodes.end() || !Equal(i->index,point))
                        return false;
                    if (i->value==0.0 && ++zeros>1u)
                        return false; // Multiple exact-zero endpoints on one face edge are not assigned.
                }
            }
            // An isolated exact-zero touch isn't silently promoted to a seam.
            for (const auto& n:seam.nodes)
                if (n.value==0.0)
                {
                    const Support key{n.index,n.index};
                    const auto i=std::lower_bound(seam.vertices.begin(),seam.vertices.end(),key,
                        [](const OpenVertex& a,const Support& b){return SupportBefore(a.key,b);});
                    if (i==seam.vertices.end() || !SupportEqual(i->key,key))
                        return false;
                }
            return true;
        }
    }

    class Contract
    {
        std::shared_ptr<const Detail::Shared> shared;
        friend struct Detail::Access;
    public:
        std::size_t InterfaceTriangles() const noexcept {return shared ? shared->faces.size() : 0;}
    };

    struct SideResult
    {
        Adaptive::Result surface;
        Adaptive::Detail::OpenBoundary interface;
        std::uint64_t cutRevision = 0;
        std::uint64_t fieldRevision = 0;
        Side side = Side::Low;
    private:
        std::shared_ptr<const Detail::Shared> prepared;
        friend struct Detail::Access;
    };

    struct PairResult { Adaptive::Result low,high; };

    namespace Detail
    {
        struct Access
        {
            static const auto& Get(const Contract& c) noexcept {return c.shared;}
            static void Set(Contract& c,std::shared_ptr<const Shared> s) noexcept {c.shared=std::move(s);}
            static const auto& Get(const SideResult& r) noexcept {return r.prepared;}
            static void Set(SideResult& r,std::shared_ptr<const Shared> s) noexcept {r.prepared=std::move(s);}
        };
    }

    // Only the immutable topology is shared. The two consumers below prepare
    // their own samples, triangle lists and metadata under their own budgets.
    inline Status Prepare(const PairRequest& request,const Cut::Leaf* low,std::size_t lowCount,
                          const Cut::Leaf* high,std::size_t highCount,Contract& out,Cut::Limits limits={})
    {
        if (request.axis>=3u || !low || !high || !lowCount || !highCount ||
            !request.cutRevision || !request.fieldRevision ||
            request.split<=Axis(request.bounds.min,request.axis) || request.split>=Axis(request.bounds.max,request.axis) ||
            Axis(request.anchor,request.axis)!=request.split)
            return Status::InvalidContract;
        const auto bottom=request.solidBottomFace;
        if (bottom && ((bottom&(bottom-1u)) || (bottom&~Detail::AllFaces) ||
                       (bottom&(PlanetTransition::FaceBit(request.axis,0)|PlanetTransition::FaceBit(request.axis,1)))))
            return Status::InvalidContract;
        const auto cap=(std::min)(limits.maxLeaves,Cut::Limits{}.maxLeaves);
        if (lowCount>cap || highCount>cap-lowCount)
            return Status::LimitExceeded;
        const auto step=request.lattice.spacing;
        int exponent=0;
        Vec3 anchor{};
        if (!(step>=0x1p-30 && step<=0x1p24) || std::frexp(step,&exponent)!=0.5 ||
            !request.lattice.Position(request.anchor,anchor) ||
            !Adaptive::Detail::Contains(request.bounds.min,request.bounds.max,request.anchor) ||
            !std::isfinite(request.normalStepMetres) || request.normalStepMetres<0.0)
            return Status::InvalidContract;

        try
        {
            const auto part=[&](const Cut::Leaf* input,std::size_t count,bool isLow) {
                for (std::size_t i=0;i!=count;++i)
                {
                    const auto j=Axis(input[i].origin,request.axis);
                    if (input[i].lod>=52 || j < -PlanetField::Lattice::MaxIndex ||
                        j > PlanetField::Lattice::MaxIndex ||
                        (isLow ? j+(std::int64_t{1}<<input[i].lod)>request.split : j<request.split))
                        return false;
                }
                return true;
            };
            if (!part(low,lowCount,true) || !part(high,highCount,false))
                return Status::InvalidCut;

            std::vector<Cut::Leaf> raw;
            raw.reserve(lowCount+highCount);
            raw.insert(raw.end(),low,low+lowCount);
            raw.insert(raw.end(),high,high+highCount);
            Cut::Result decorated;
            const auto cut=Cut::Decorate(request.bounds,raw.data(),raw.size(),decorated,limits);
            if (cut!=Cut::Status::Ok)
                return cut==Cut::Status::LimitExceeded ? Status::LimitExceeded : Status::InvalidCut;

            auto next=std::make_shared<Detail::Shared>();
            next->request=request;
            const auto h=request.normalStepMetres==0.0 ? step/128.0 : request.normalStepMetres;
            next->boxes.fill({request.bounds.min,request.bounds.max,request.anchor,request.lattice,h});
            Cut::Detail::SetAxis(next->boxes[0].max,request.axis,request.split);
            Cut::Detail::SetAxis(next->boxes[1].min,request.axis,request.split);
            for (const auto& cell:decorated.cells)
            {
                const auto side=Axis(cell.origin,request.axis)<request.split ? 0u : 1u;
                next->cells[side].push_back(cell);
            }
            if (next->cells[0].size()!=lowCount || next->cells[1].size()!=highCount)
                return Status::InvalidCut;

            std::vector<Detail::Face> opposite;
            const auto a=Detail::SideFaces(request,next->cells[0],next->faces);
            if (a!=Status::Ok) return a;
            const auto b=Detail::SideFaces(request,next->cells[1],opposite);
            if (b!=Status::Ok) return b;
            if (next->faces.size()!=opposite.size())
                return Status::InterfaceMismatch;
            for (std::size_t i=0;i!=opposite.size();++i)
                if (!Detail::SameKeys(next->faces[i],opposite[i]) || next->faces[i].winding!=-opposite[i].winding)
                    return Status::InterfaceMismatch;

            Detail::Access::Set(out,std::move(next));
            return Status::Ok;
        }
        catch (const std::bad_alloc&) {return Status::LimitExceeded;}
        catch (const std::length_error&) {return Status::LimitExceeded;}
    }

    template<class Sample>
    Status ExtractSide(const Contract& contract,Side side,std::uint64_t sourceRevision,
                       Sample&& sample,SideResult& out,Adaptive::Limits limits={})
    {
        const auto& pair=Detail::Access::Get(contract);
        const unsigned i=static_cast<unsigned>(side);
        if (!pair || i>1)
            return Status::InvalidContract;
        if (sourceRevision!=pair->request.fieldRevision)
            return Status::RevisionMismatch;

        SideResult next;
        next.cutRevision=pair->request.cutRevision;
        next.fieldRevision=sourceRevision;
        next.side=side;
        next.interface.axis=pair->request.axis;
        next.interface.face=PlanetTransition::FaceBit(pair->request.axis,side==Side::Low?1u:0u);
        const auto bottom=pair->request.solidBottomFace;
        if (bottom)
        {
            next.interface.solidFace=bottom;
            next.interface.clipFaces=static_cast<std::uint8_t>(
                Detail::AllFaces & ~(next.interface.face | bottom | Detail::Opposite(bottom)));
        }
        const auto& cells=pair->cells[i];
        const auto built=Adaptive::Detail::ExtractWithBoundary(pair->boxes[i],cells.data(),cells.size(),
            std::forward<Sample>(sample),next.surface,limits,&next.interface);
        if (built!=Adaptive::Status::Ok)
            return Detail::Translate(built);
        Detail::SortContents(next.interface);
        if (!Detail::Unambiguous(*pair,next.interface))
            return Status::AmbiguousSeam;
        Detail::Access::Set(next,pair);
        out=std::move(next);
        return Status::Ok;
    }

    inline Status Validate(const Contract& contract,const SideResult& low,const SideResult& high) noexcept
    {
        const auto& pair=Detail::Access::Get(contract);
        if (!pair || low.side!=Side::Low || high.side!=Side::High)
            return Status::InvalidContract;
        if (Detail::Access::Get(low)!=pair || Detail::Access::Get(high)!=pair ||
            low.fieldRevision!=pair->request.fieldRevision || high.fieldRevision!=pair->request.fieldRevision ||
            low.cutRevision!=pair->request.cutRevision || high.cutRevision!=pair->request.cutRevision)
            return Status::RevisionMismatch;

        const auto& a=low.interface;
        const auto& b=high.interface;
        if (a.nodes.size()!=b.nodes.size() || a.vertices.size()!=b.vertices.size() || a.edges.size()!=b.edges.size())
            return Status::InterfaceMismatch;
        for (std::size_t i=0;i!=a.nodes.size();++i)
            if (!Equal(a.nodes[i].index,b.nodes[i].index) || !Detail::SameBits(a.nodes[i].value,b.nodes[i].value))
                return Status::InterfaceMismatch;
        for (std::size_t i=0;i!=a.vertices.size();++i)
            if (!Detail::SupportEqual(a.vertices[i].key,b.vertices[i].key) ||
                !Detail::SameVector(a.vertices[i].vertex.position,b.vertices[i].vertex.position) ||
                !Detail::SameVector(a.vertices[i].vertex.normal,b.vertices[i].vertex.normal))
                return Status::InterfaceMismatch;
        for (std::size_t i=0;i!=a.edges.size();++i)
            if (!Detail::SupportEqual(a.edges[i].a,b.edges[i].a) || !Detail::SupportEqual(a.edges[i].b,b.edges[i].b) ||
                !((a.edges[i].winding==1 && b.edges[i].winding==-1) ||
                  (a.edges[i].winding==-1 && b.edges[i].winding==1)))
                return Status::InterfaceMismatch;
        return Status::Ok;
    }

    // No state is visible until both independently generated boundaries agree.
    inline Status Accept(const Contract& contract,SideResult&& low,SideResult&& high,PairResult& out)
    {
        const auto ready=Validate(contract,low,high);
        if (ready!=Status::Ok)
            return ready;
        out={std::move(low.surface),std::move(high.surface)};
        // A moved-from pair is not a new revision and cannot replace live data.
        Detail::Access::Set(low,{});
        Detail::Access::Set(high,{});
        return Status::Ok;
    }
}
#pragma pop_macro("interface")
