#pragma once

#include "fieldsurface.h"
#include "planettransition.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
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
        Ok, InvalidCut, InvalidSample, BoundaryNotOutside, NonManifoldEdge, LimitExceeded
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

        inline bool ValidateBalanceAndMasks(const PlanetTransition::Cell* cells, std::size_t count,
                                            const CellLookup& known, std::uint64_t levels) noexcept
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
                              Limits limits, std::vector<Node>& nodes, std::vector<Tet>& tets)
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
            return ValidateBalanceAndMasks(cells,count,owners,levels) ? Status::Ok : Status::InvalidCut;
        }
    }

    // Bounded reference extractor for an explicitly supplied dyadic cut. It
    // verifies a conforming, strongly balanced box before calling the sampler.
    // Each outer boundary node must be strictly positive; a zero or negative
    // sample is rejected rather than returning a clipped or border-touching mesh.
    // The callback takes absolute planet-local metres and returns a continuous
    // negative-inside scalar. As with the regular extractor, a surface not
    // resolved by lattice signs can be missed. Paired oriented edge incidence
    // is checked, not vertex-link manifoldness of arbitrary singular fields.
    // All outputs (including statistics) are replaced only on success.
    template<class Sample>
    Status Extract(const Request& request, const PlanetTransition::Cell* cells, std::size_t count,
                   Sample&& sample, Result& out, Limits limits = {})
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
            const double far = (std::max)(std::abs(a),std::abs(b));
            return std::isfinite(h) && h > 0 && std::isfinite(far+h) && far+h > far && far-h < far;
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
            const auto topology = Prepare(request,cells,count,limits,nodes,tets);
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

            // Check closure before evaluating interior nodes.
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
                    if (boundary && !(node.value > 0.0))
                        return Status::BoundaryNotOutside;
                }
            work.latticeSamples = static_cast<std::uint32_t>(nodes.size());
            work.tetrahedra = static_cast<std::uint32_t>(tets.size());

            auto& mesh = work.mesh;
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

            if (!ValidateOutputEdges(mesh))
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
