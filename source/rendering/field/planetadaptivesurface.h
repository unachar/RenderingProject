#pragma once

#include "fieldsurface.h"
#include "planettransition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace UnifiedField::PlanetAdaptiveSurface
{
    using PlanetField::Index3;

    struct Request
    {
        Index3 min{}, max{};           // Complete, axis-aligned box in finest lattice indices.
        Index3 anchor{};               // Mesh coordinates are relative to this point, inside the box.
        PlanetField::Lattice lattice{};
        double normalStepMetres = 0.0; // Zero uses 1/128 of the finest spacing, common to every LOD.
    };

    struct Limits
    {
        std::uint32_t maxCells = 8192;
        std::uint32_t maxTetrahedra = 65536;
        std::uint32_t maxLatticeSamples = 65536;
        std::uint32_t maxFieldCalls = 1048576;
        std::uint32_t maxVertices = 65536;
        std::uint32_t maxTriangles = 131072;
    };

    struct Result
    {
        Vec3 origin{};                  // Planet-local metres in double.
        FieldSurface::Mesh mesh;        // Offsets from origin; do not float-convert absolute positions.
        std::uint32_t tetrahedra = 0;
        std::uint32_t latticeSamples = 0;
        std::uint32_t fieldCalls = 0;
    };

    enum class Status {
        Ok, InvalidCut, InvalidSample, BoundaryNotOutside, NonManifoldEdge, LimitExceeded,
        SolidBoundaryNotInside
    };

    namespace Detail
    {
        using Id = FieldSurface::detail::Id;
        using Position = FieldSurface::Vec3;
        using Tet = std::array<Id,4>;
        using Face = std::array<Id,3>;

        inline std::int64_t Axis(Index3 a, unsigned i) noexcept
        {
            return i == 0 ? a.x : i == 1 ? a.y : a.z;
        }

        inline bool Equal(Index3 a, Index3 b) noexcept
        {
            return a.x == b.x && a.y == b.y && a.z == b.z;
        }

        inline bool Before(Index3 a, Index3 b) noexcept
        {
            return a.x != b.x ? a.x < b.x : a.y != b.y ? a.y < b.y : a.z < b.z;
        }

        inline bool Contains(Index3 lo, Index3 hi, Index3 p) noexcept
        {
            return lo.x <= p.x && p.x <= hi.x && lo.y <= p.y && p.y <= hi.y && lo.z <= p.z && p.z <= hi.z;
        }

        inline std::uint64_t Mix(std::uint64_t h, std::uint64_t value) noexcept
        {
            return h ^ (value + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u));
        }

        struct NodeHash
        {
            std::size_t operator()(Index3 p) const noexcept
            {
                return static_cast<std::size_t>(Mix(Mix(static_cast<std::uint64_t>(p.x),
                                                         static_cast<std::uint64_t>(p.y)),
                                                    static_cast<std::uint64_t>(p.z)));
            }
        };

        struct NodeEqual
        {
            bool operator()(Index3 a, Index3 b) const noexcept { return Equal(a,b); }
        };

        struct CellKey
        {
            Index3 origin;
            std::uint32_t lod;

            bool operator==(const CellKey& rhs) const noexcept
            {
                return lod == rhs.lod && Equal(origin,rhs.origin);
            }
        };

        struct CellHash
        {
            std::size_t operator()(const CellKey& key) const noexcept
            {
                return static_cast<std::size_t>(Mix(NodeHash{}(key.origin), key.lod));
            }
        };

        struct FaceHash
        {
            std::size_t operator()(const Face& f) const noexcept
            {
                return static_cast<std::size_t>(Mix(Mix(f[0],f[1]),f[2]));
            }
        };

        struct Incidence { int winding = 0; unsigned count = 0; };

        struct Node
        {
            Index3 index;
            Position local;
            std::uint8_t boundary = 0;
            double value = 0.0;
        };

        using CellLookup = std::unordered_set<CellKey, CellHash>;

        inline std::int64_t AlignedLower(std::int64_t i, std::int64_t phase, std::int64_t span) noexcept
        {
            // All operands are at most ~2^53, including outward probes from a valid cell.
            const auto rem = (i - phase) % span;
            return i - (rem < 0 ? rem + span : rem);
        }

        inline Index3 CoveringOrigin(Index3 p, Index3 phase, std::int64_t span) noexcept
        {
            return {AlignedLower(p.x,phase.x,span), AlignedLower(p.y,phase.y,span),
                    AlignedLower(p.z,phase.z,span)};
        }


        inline bool OnOuterFace(const PlanetTransition::Cell& cell, const Request& request,
                                unsigned axis, unsigned side) noexcept
        {
            return side ? Axis(cell.origin,axis)+(std::int64_t{1}<<cell.lod)==Axis(request.max,axis)
                        : Axis(cell.origin,axis)==Axis(request.min,axis);
        }

        // Private seam data for the pair wrapper. No public caller can use the
        // relaxed box rule without separately certifying its adjoining cut.
        struct Support { Index3 a{}, b{}; };
        inline bool SupportBefore(const Support& a,const Support& b) noexcept
        {
            return Equal(a.a,b.a) ? Before(a.b,b.b) : Before(a.a,b.a);
        }
        struct OpenNode { Index3 index; double value; };
        struct OpenVertex { Support key; FieldSurface::Vertex vertex; };
        struct OpenEdge { Support a,b; int winding; };
        struct OpenBoundary
        {
            std::uint8_t face = 0; // Independently validated shared face.
            unsigned axis = 0;
            std::uint8_t clipFaces = 0; // Intentionally open *exterior*, never a shared seam.
            std::uint8_t solidFace = 0;
            static constexpr std::uint32_t MaxNodes = 16384;
            static constexpr std::uint32_t MaxEdges = 32768;
            std::vector<OpenNode> nodes;
            std::vector<OpenVertex> vertices;
            std::vector<OpenEdge> edges;
        };
        struct VertexSource { Support key; std::uint8_t boundary = 0; };

        inline bool ValidateBalanceAndMasks(const PlanetTransition::Cell* cells, std::size_t count,
                                            const CellLookup& known, std::uint64_t levels,
                                            const Request* request = nullptr, std::uint8_t openFace = 0) noexcept
        {
            for (std::size_t i = 0; i != count; ++i)
            {
                const auto& cell = cells[i];
                const auto stride = std::int64_t{1} << cell.lod;
                for (auto lod = cell.lod + 1u; lod < 52u && (levels >> lod); ++lod)
                {
                    if ((levels & (std::uint64_t{1} << lod)) == 0)
                        continue;
                    const auto span = std::int64_t{1} << lod;
                    const auto hasLarger = [&](Index3 probe) {
                        return known.find({CoveringOrigin(probe,cell.phase,span),lod}) != known.end();
                    };
                    if (hasLarger(cell.origin))
                        return false; // Overlapping dyadic leaves.
                    if (lod == cell.lod + 1u)
                        continue;

                    // Probe the 26 touching directions. For a strictly larger
                    // aligned leaf, one finest-grid quantum there is sufficient
                    // to find the contact, including edge-only and corner-only.
                    const std::int64_t offsets[3] = {-1,0,stride};
                    for (unsigned x = 0; x != 3; ++x)
                        for (unsigned y = 0; y != 3; ++y)
                            for (unsigned z = 0; z != 3; ++z)
                            {
                                if (x == 1 && y == 1 && z == 1)
                                    continue;
                                if (hasLarger({cell.origin.x+offsets[x], cell.origin.y+offsets[y],
                                               cell.origin.z+offsets[z]}))
                                    return false;
                            }
                }

                std::uint8_t expectedFine = 0;
                if (cell.lod != 0 && (levels & (std::uint64_t{1} << (cell.lod - 1))) != 0)
                {
                    for (unsigned axis = 0; axis != 3; ++axis)
                    {
                        for (unsigned side = 0; side != 2; ++side)
                        {
                            auto p = cell.origin;
                            const auto offset = side ? stride : -stride / 2;
                            if (axis == 0) p.x += offset;
                            if (axis == 1) p.y += offset;
                            if (axis == 2) p.z += offset;
                            // In a balanced, conforming box, a finer cell at
                            // the low face corner implies the four fine tiles.
                            if (known.find({p,cell.lod-1}) != known.end())
                                expectedFine |= PlanetTransition::FaceBit(axis,side);
                        }
                    }
                }
                if (request && openFace)
                    for (unsigned axis=0;axis!=3;++axis)
                        for (unsigned side=0;side!=2;++side)
                        {
                            const auto bit=PlanetTransition::FaceBit(axis,side);
                            if ((openFace&bit) && OnOuterFace(cell,*request,axis,side))
                                expectedFine |= cell.fineFaces & bit;
                        }
                if (cell.fineFaces != expectedFine)
                    return false;
            }
            return true;
        }

        inline std::uint8_t Boundary(Index3 p, const Request& request) noexcept
        {
            std::uint8_t mask = 0;
            for (unsigned a = 0; a != 3; ++a)
            {
                if (Axis(p,a) == Axis(request.min,a))
                    mask |= PlanetTransition::FaceBit(a,0);
                if (Axis(p,a) == Axis(request.max,a))
                    mask |= PlanetTransition::FaceBit(a,1);
            }
            return mask;
        }

        inline bool ValidateOutputEdges(const FieldSurface::Mesh& mesh)
        {
            std::unordered_map<std::uint64_t, Incidence> edges;
            for (std::size_t i = 0; i != mesh.indices.size(); i += 3)
                for (unsigned j = 0; j != 3; ++j)
                {
                    const auto a = mesh.indices[i+j], b = mesh.indices[i+(j+1u)%3u];
                    const auto key = (std::uint64_t((std::min)(a,b)) << 32u) | (std::max)(a,b);
                    auto& incidence = edges[key];
                    if (++incidence.count > 2u)
                        return false;
                    incidence.winding += a < b ? 1 : -1;
                }
            for (const auto& item : edges)
                if (item.second.count != 2u || item.second.winding != 0)
                    return false;
            return true;
        }

        inline Status Prepare(const Request& request, const PlanetTransition::Cell* cells, std::size_t count,
                              Limits limits, std::vector<Node>& nodes, std::vector<Tet>& tets,
                              std::uint8_t openFace = 0)
        {
            std::unordered_map<Index3, Id, NodeHash, NodeEqual> nodeIds;
            std::unordered_map<Face, Incidence, FaceHash> faceIncidences;
            CellLookup owners;
            std::uint64_t levels = 0;
            std::array<PlanetTransition::Tetrahedron, PlanetTransition::MaxTetrahedra> pending{};
            constexpr unsigned outward[4][3] = {{1,2,3}, {0,3,2}, {0,1,3}, {0,2,1}};
            for (std::size_t n = 0; n != count; ++n)
            {
                const auto& cell = cells[n];
                if (!Equal(cell.phase,cells[0].phase))
                    return Status::InvalidCut;
                std::size_t produced = 0;
                if (PlanetTransition::Build(cell,pending.data(),pending.size(),produced) != PlanetTransition::Status::Ok)
                    return Status::InvalidCut;
                if (produced > limits.maxTetrahedra - tets.size())
                    return Status::LimitExceeded;
                if (!owners.emplace(CellKey{cell.origin,cell.lod}).second)
                    return Status::InvalidCut;
                levels |= std::uint64_t{1} << cell.lod;

                for (std::size_t t = 0; t != produced; ++t)
                {
                    Tet tet{};
                    for (unsigned i = 0; i != 4; ++i)
                    {
                        const auto p = pending[t][i];
                        if (!Contains(request.min,request.max,p))
                            return Status::InvalidCut;
                        const auto node = nodeIds.find(p);
                        if (node != nodeIds.end())
                        {
                            tet[i] = node->second;
                            continue;
                        }
                        if (nodes.size() >= limits.maxLatticeSamples || nodes.size() >= limits.maxFieldCalls)
                            return Status::LimitExceeded;
                        const double spacing = request.lattice.spacing;
                        const Position local{static_cast<double>(p.x-request.anchor.x)*spacing,
                                             static_cast<double>(p.y-request.anchor.y)*spacing,
                                             static_cast<double>(p.z-request.anchor.z)*spacing};
                        tet[i] = static_cast<Id>(nodes.size());
                        nodeIds.emplace(p,tet[i]);
                        nodes.push_back({p,local,Boundary(p,request),0.0});
                    }
                    for (const auto& side : outward)
                    {
                        const Id a = tet[side[0]], b = tet[side[1]], c = tet[side[2]];
                        const unsigned inversions = (a>b) + (a>c) + (b>c);
                        Face f{a,b,c};
                        std::sort(f.begin(),f.end());
                        auto& incidence = faceIncidences[f];
                        if (++incidence.count > 2u)
                            return Status::InvalidCut;
                        incidence.winding += inversions & 1u ? -1 : 1;
                    }
                    tets.push_back(tet);
                }
            }

            for (const auto& item : faceIncidences)
            {
                const auto& f = item.first;
                const auto& a = item.second;
                const auto onOuter = nodes[f[0]].boundary & nodes[f[1]].boundary & nodes[f[2]].boundary;
                if (onOuter ? a.count != 1u : a.count != 2u || a.winding != 0)
                    return Status::InvalidCut;
            }
            return ValidateBalanceAndMasks(cells,count,owners,levels,&request,openFace) ? Status::Ok : Status::InvalidCut;
        }

        inline Status CollectOpenEdges(const FieldSurface::Mesh& mesh,const std::vector<VertexSource>& sources,
                                       OpenBoundary& seam)
        {
            const auto openFaces=static_cast<std::uint8_t>(seam.face|seam.clipFaces);
            std::unordered_map<std::uint64_t,Incidence> edges;
            for (std::size_t i=0;i!=mesh.indices.size();i+=3)
            {
                if (sources[mesh.indices[i]].boundary & sources[mesh.indices[i+1]].boundary &
                    sources[mesh.indices[i+2]].boundary & openFaces)
                    return Status::NonManifoldEdge; // A surface face is coplanar with an open plane.
                for (unsigned j=0;j!=3;++j)
                {
                    const auto a=mesh.indices[i+j],b=mesh.indices[i+(j+1)%3];
                    const auto key=(std::uint64_t((std::min)(a,b))<<32u)|(std::max)(a,b);
                    auto& edge=edges[key];
                    if (++edge.count>2u)
                        return Status::NonManifoldEdge;
                    edge.winding+=a<b?1:-1;
                }
            }
            struct Degree { unsigned shared=0, exterior=0; };
            std::unordered_map<Id,Degree> degrees;
            std::uint32_t boundaryEdges=0;
            for (const auto& item:edges)
            {
                const auto a=static_cast<Id>(item.first>>32u), b=static_cast<Id>(item.first);
                const auto planes=sources[a].boundary & sources[b].boundary & openFaces;
                if (item.second.count==2u)
                {
                    if (planes || item.second.winding!=0)
                        return Status::NonManifoldEdge;
                    continue;
                }
                // A true boundary edge lies on exactly one plane, not along a
                // box corner where exterior and shared ownership are ambiguous.
                if (!planes || (planes&(planes-1)))
                    return Status::NonManifoldEdge;
                if (++boundaryEdges>OpenBoundary::MaxEdges)
                    return Status::LimitExceeded;
                if (planes==seam.face)
                {
                    auto from=sources[a].key,to=sources[b].key;
                    int winding=item.second.winding;
                    if (SupportBefore(to,from))
                    {
                        std::swap(from,to);
                        winding=-winding;
                    }
                    seam.edges.push_back({from,to,winding});
                    ++degrees[a].shared; ++degrees[b].shared;
                }
                else
                {
                    ++degrees[a].exterior; ++degrees[b].exterior;
                }
            }
            for (const auto& item:degrees)
            {
                // A shared contour either continues on this face, or exits
                // into one exterior contour. A hanging endpoint is invalid.
                if (item.second.shared+item.second.exterior!=2u)
                    return Status::NonManifoldEdge;
                if (item.second.shared==0u)
                    continue;
                if (seam.vertices.size()>=OpenBoundary::MaxNodes)
                    return Status::LimitExceeded;
                seam.vertices.push_back({sources[item.first].key,mesh.vertices[item.first]});
            }
            return Status::Ok;
        }

        template<class Sample>
        bool FinishOpenVertices(const FieldSurface::Mesh& mesh,OpenBoundary& seam,double plane,double h,
                                const Position& origin,const Sample& sample)
        {
            using PointKey=std::array<double,3>;
            std::map<PointKey,const FieldSurface::Vertex*> live;
            for (const auto& v:mesh.vertices)
            {
                const PointKey p{v.position.x,v.position.y,v.position.z};
                if (p[seam.axis]==plane && !live.emplace(p,&v).second)
                    return false; // Numeric alias or singular vertex.
            }
            if (live.size()!=seam.vertices.size())
                return false;
            for (auto& entry:seam.vertices)
            {
                const auto p=entry.vertex.position;
                const auto v=live.find({p.x,p.y,p.z});
                if (v==live.end())
                    return false;
                const Position world{origin.x+p.x,origin.y+p.y,origin.z+p.z};
                const Position probes[]={{world.x+h,world.y,world.z},{world.x-h,world.y,world.z},
                                         {world.x,world.y+h,world.z},{world.x,world.y-h,world.z},
                                         {world.x,world.y,world.z+h},{world.x,world.y,world.z-h}};
                double f[6]{};
                double scale=0;
                for (unsigned i=0;i!=6;++i)
                {
                    f[i]=sample(probes[i]);
                    if (!std::isfinite(f[i])) return false;
                    scale=(std::max)(scale,std::abs(f[i]));
                }
                // Same derivative as finishMesh, but don't allow the mesh-side
                // first-triangle fallback for vertices shared between regions.
                if (!(scale>0)) return false;
                const auto dx=probes[0].x-probes[1].x,dy=probes[2].y-probes[3].y,dz=probes[4].z-probes[5].z;
                if (!(dx>0 && dy>0 && dz>0)) return false;
                const Position gradient{(f[0]/scale-f[1]/scale)/dx,(f[2]/scale-f[3]/scale)/dy,
                                        (f[4]/scale-f[5]/scale)/dz};
                const auto normal=FieldSurface::detail::unit(gradient);
                const auto stored=v->second->normal;
                if (FieldSurface::detail::magnitudeScale(normal)==0.0 ||
                    normal.x!=stored.x || normal.y!=stored.y || normal.z!=stored.z)
                    return false;
                entry.vertex=*v->second;
            }
            return true;
        }

    }

    namespace Detail
    {
    // Bounded reference extractor for an explicitly supplied dyadic cut. It
    // verifies a conforming, strongly balanced box before calling the sampler.
    // Closed callers require every outer node to be positive. The private pair
    // wrapper may supply separately certified shared and exterior planes.
    // The callback takes absolute planet-local metres and returns a continuous
    // negative-inside scalar. As with the regular extractor, a surface not
    // resolved by lattice signs can be missed. Paired oriented edge incidence
    // is checked, not vertex-link manifoldness of arbitrary singular fields.
    // All outputs (including statistics) are replaced only on success.
    template<class Sample>
    Status ExtractWithBoundary(const Request& request, const PlanetTransition::Cell* cells, std::size_t count,
                               Sample&& sample, Result& out, Limits limits, Detail::OpenBoundary* open)
    {
        using namespace Detail;
        const Limits hard{};
        limits = {(std::min)(limits.maxCells,hard.maxCells), (std::min)(limits.maxTetrahedra,hard.maxTetrahedra),
                  (std::min)(limits.maxLatticeSamples,hard.maxLatticeSamples),
                  (std::min)(limits.maxFieldCalls,hard.maxFieldCalls), (std::min)(limits.maxVertices,hard.maxVertices),
                  (std::min)(limits.maxTriangles,hard.maxTriangles)};
        if (!cells || !count)
            return Status::InvalidCut;
        if (count > limits.maxCells || count > limits.maxTetrahedra / 6u)
            return Status::LimitExceeded;

        Result work;
        Vec3 lo{}, hi{};
        int exponent = 0;
        const double spacing = request.lattice.spacing;
        if (!(spacing >= 0x1p-30 && spacing <= 0x1p24) || std::frexp(spacing,&exponent) != 0.5 ||
            !request.lattice.Position(request.min,lo) || !request.lattice.Position(request.max,hi) ||
            !request.lattice.Position(request.anchor,work.origin) ||
            !Contains(request.min,request.max,request.anchor) || !(hi.x>lo.x && hi.y>lo.y && hi.z>lo.z))
            return Status::InvalidCut;

        const double h = request.normalStepMetres == 0.0 ? spacing / 128.0 : request.normalStepMetres;
        const auto viable = [h](double a, double b) {
            const double magnitude = (std::max)(std::abs(a),std::abs(b));
            return std::isfinite(h) && h > 0 && std::isfinite(magnitude+h) && magnitude+h > magnitude && magnitude-h < magnitude;
        };
        const auto span = [&](unsigned a) {
            return static_cast<double>(Axis(request.max,a)-Axis(request.min,a))*spacing;
        };
        if (!viable(lo.x,hi.x) || !viable(lo.y,hi.y) || !viable(lo.z,hi.z) ||
            !viable(0.0,span(0)) || !viable(0.0,span(1)) || !viable(0.0,span(2)))
            return Status::InvalidCut;

        try
        {
            std::vector<Node> nodes;
            std::vector<Tet> tets;
            const auto topology = Prepare(request,cells,count,limits,nodes,tets,open ? open->face : 0);
            if (topology != Status::Ok)
                return topology;

            Status status = Status::Ok;
            const auto evaluate = [&](Vec3 p) -> double {
                if (status != Status::Ok)
                    return std::numeric_limits<double>::quiet_NaN();
                if (work.fieldCalls >= limits.maxFieldCalls)
                {
                    status = Status::LimitExceeded;
                    return std::numeric_limits<double>::quiet_NaN();
                }
                ++work.fieldCalls;
                const double value = sample(p);
                if (!std::isfinite(value))
                    status = Status::InvalidSample;
                return value;
            };

            // Check strict exterior signs before evaluating interior nodes.
            const auto solid=static_cast<std::uint8_t>(open ? open->solidFace : 0);
            const auto openFaces=static_cast<std::uint8_t>(open ? open->face|open->clipFaces : 0);
            for (bool boundary : {true,false})
                for (auto& node : nodes)
                {
                    if ((node.boundary != 0) != boundary)
                        continue;
                    Vec3 p{};
                    if (!request.lattice.Position(node.index,p))
                        return Status::InvalidCut;
                    node.value = evaluate(p);
                    if (status != Status::Ok)
                        return status;
                    if (open && (node.boundary & open->face))
                    {
                        if (open->nodes.size()>=OpenBoundary::MaxNodes)
                            return Status::LimitExceeded;
                        open->nodes.push_back({node.index,node.value==0.0?0.0:node.value});
                    }
                    if ((node.boundary&solid) && !(node.value<0.0))
                        return Status::SolidBoundaryNotInside;
                    if ((node.boundary&~(openFaces|solid)) && !(node.value>0.0))
                        return Status::BoundaryNotOutside;
                }
            work.latticeSamples = static_cast<std::uint32_t>(nodes.size());
            work.tetrahedra = static_cast<std::uint32_t>(tets.size());

            auto& mesh = work.mesh;
            std::vector<VertexSource> sources;
            const auto point = [&](Id i) { return nodes[i].local; };
            {
                std::unordered_map<std::uint64_t, Id> vertices;
                const auto vertex = [&](Id a, Id b) -> Id {
                    if (status != Status::Ok)
                        return 0;
                    if (Before(nodes[b].index,nodes[a].index))
                        std::swap(a,b);
                    if (nodes[a].value == 0.0) b = a;
                    else if (nodes[b].value == 0.0) a = b;
                    const auto key = (std::uint64_t(a)<<32u) | b;
                    const auto existing = vertices.find(key);
                    if (existing != vertices.end())
                        return existing->second;
                    if (mesh.vertices.size() >= limits.maxVertices)
                    {
                        status = Status::LimitExceeded;
                        return 0;
                    }
                    auto p = point(a);
                    if (a != b)
                    {
                        const double t = FieldSurface::detail::edgeFraction(nodes[a].value,nodes[b].value);
                        const auto q = point(b);
                        p = {p.x+(q.x-p.x)*t,p.y+(q.y-p.y)*t,p.z+(q.z-p.z)*t};
                    }
                    const auto i = static_cast<Id>(mesh.vertices.size());
                    vertices.emplace(key,i);
                    mesh.vertices.push_back({p,{}});
                    if (open)
                        sources.push_back({{nodes[a].index,nodes[b].index},
                                           static_cast<std::uint8_t>(nodes[a].boundary&nodes[b].boundary)});
                    return i;
                };
                const auto tri = [&](Id a, Id b, Id c, Position towardAir) {
                    if (status != Status::Ok || a==b || b==c || c==a)
                        return;
                    const auto n = FieldSurface::detail::triangleNormal(mesh.vertices[a].position,
                        mesh.vertices[b].position,mesh.vertices[c].position);
                    if (FieldSurface::detail::magnitudeScale(n) == 0.0)
                        return;
                    if (FieldSurface::detail::dot(n,towardAir) < 0.0)
                        std::swap(b,c);
                    if (mesh.indices.size()/3u >= limits.maxTriangles)
                    {
                        status = Status::LimitExceeded;
                        return;
                    }
                    mesh.indices.insert(mesh.indices.end(),{a,b,c});
                };
                constexpr Id local[4] = {0,1,2,3};
                for (const auto& t : tets)
                {
                    unsigned mask = 0;
                    for (unsigned i = 0; i != 4; ++i)
                        if (nodes[t[i]].value < 0.0)
                            mask |= 1u << i;
                    if (mask != 0 && mask != 15)
                        FieldSurface::detail::polygonizeTet(local,t.data(),mask,point,vertex,tri);
                    if (status != Status::Ok)
                        return status;
                }
            }

            if (open)
            {
                const auto boundary=CollectOpenEdges(mesh,sources,*open);
                if (boundary!=Status::Ok)
                    return boundary;
            }
            else if (!ValidateOutputEdges(mesh))
                return Status::NonManifoldEdge;
            const auto absolute = [&](Position local) -> Position {
                return {work.origin.x+local.x,work.origin.y+local.y,work.origin.z+local.z};
            };
            const auto normalSample = [&](Position p) { return evaluate({p.x,p.y,p.z}); };
            const auto normals = FieldSurface::detail::finishMesh(mesh,normalSample,{h,h,h},absolute);
            if (status != Status::Ok)
                return status;
            if (normals != FieldSurface::Status::Ok)
                return normals == FieldSurface::Status::InvalidGrid ? Status::InvalidCut : Status::InvalidSample;
            if (open)
            {
                const bool high=(open->face&PlanetTransition::FaceBit(open->axis,1))!=0;
                const auto index=Axis(high?request.max:request.min,open->axis);
                const auto plane=static_cast<double>(index-Axis(request.anchor,open->axis))*spacing;
                const Position offset{work.origin.x,work.origin.y,work.origin.z};
                if (!FinishOpenVertices(mesh,*open,plane,h,offset,normalSample))
                    return status!=Status::Ok ? status : Status::NonManifoldEdge;
            }
            out = std::move(work);
            return Status::Ok;
        }
        catch (const std::bad_alloc&)
        {
            return Status::LimitExceeded;
        }
        catch (const std::length_error&)
        {
            return Status::LimitExceeded;
        }
        catch (...)
        {
            return Status::InvalidSample;
        }
    }

    }

    template<class Sample>
    Status Extract(const Request& request, const PlanetTransition::Cell* cells, std::size_t count,
                   Sample&& sample, Result& out, Limits limits = {})
    {
        return Detail::ExtractWithBoundary(request,cells,count,std::forward<Sample>(sample),out,limits,nullptr);
    }
}
