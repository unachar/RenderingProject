#pragma once

#include "planettransition.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <utility>
#include <vector>

// Bounded planning for complete integer boxes. Publishes no runtime resources;
// a caller moves only a successful, self-contained cut to an extractor.
namespace UnifiedField::PlanetAdaptiveCut
{
    using PlanetField::Index3;

    struct Request
    {
        Index3 min{}, max{};          // Half-open finest-lattice box; endpoints align to rootLod.
        Index3 phase{};              // Common dyadic alignment in finest-grid indices.
        std::uint32_t rootLod = 0;   // Largest permitted cell width is 2^rootLod.
        std::uint32_t minLod = 0;    // Smallest permitted width is 2^minLod.
    };

    struct Leaf
    {
        Index3 origin{};
        std::uint32_t lod = 0;
    };

    struct Focus
    {
        Index3 min{}, max{};        // Half-open selection. Parts outside the cut are ignored.
        std::uint32_t targetLod = 0;
    };

    struct Limits
    {
        std::uint32_t maxLeaves = 8192;
        std::uint32_t maxTetrahedra = 65536;
        std::uint32_t maxRefineCalls = 32768;
        std::uint32_t maxCoverageVisits = 16384;
        std::uint32_t maxNeighborLookups = 4194304;
        std::uint32_t maxFoci = 32;
    };

    inline constexpr std::uint32_t MaxLodSpan = 12;

    struct Statistics
    {
        std::uint32_t refineCalls = 0;
        std::uint32_t requestedSplits = 0;
        std::uint32_t balanceSplits = 0;
        std::uint32_t coverageVisits = 0;
        std::uint32_t neighborLookups = 0;
        std::uint32_t tetrahedra = 0;
        std::uint32_t mixedFaces = 0;  // Counted on the coarse side.
        std::uint32_t edgeOnlyCells = 0;
    };

    struct Result
    {
        std::vector<PlanetTransition::Cell> cells;
        Statistics stats;
    };

    enum class Status { Ok, InvalidRequest, InvalidCut, LimitExceeded, RefineFailed };

    namespace Detail
    {
        inline std::int64_t Axis(Index3 p, unsigned axis) noexcept
        {
            return axis == 0 ? p.x : axis == 1 ? p.y : p.z;
        }

        inline void SetAxis(Index3& p, unsigned axis, std::int64_t v) noexcept
        {
            if (axis == 0) p.x = v;
            else if (axis == 1) p.y = v;
            else p.z = v;
        }

        inline Index3 Add(Index3 a, Index3 b) noexcept { return {a.x+b.x,a.y+b.y,a.z+b.z}; }

        inline bool Equal(Index3 a, Index3 b) noexcept { return a.x==b.x && a.y==b.y && a.z==b.z; }

        inline bool Before(const Leaf& a, const Leaf& b) noexcept
        {
            if (a.origin.x != b.origin.x) return a.origin.x < b.origin.x;
            if (a.origin.y != b.origin.y) return a.origin.y < b.origin.y;
            if (a.origin.z != b.origin.z) return a.origin.z < b.origin.z;
            return a.lod < b.lod;
        }

        struct LeafEqual
        {
            bool operator()(const Leaf& a,const Leaf& b) const noexcept
            {
                return Equal(a.origin,b.origin) && a.lod==b.lod;
            }
        };

        struct LeafHash
        {
            std::size_t operator()(const Leaf& cell) const noexcept
            {
                const auto mix = [](std::uint64_t h,std::uint64_t x) {
                    return h ^ (x+0x9e3779b97f4a7c15ull+(h<<6u)+(h>>2u));
                };
                return static_cast<std::size_t>(mix(mix(mix(static_cast<std::uint64_t>(cell.origin.x),
                                                             static_cast<std::uint64_t>(cell.origin.y)),
                                                         static_cast<std::uint64_t>(cell.origin.z)),cell.lod));
            }
        };

        using Leaves = std::unordered_set<Leaf,LeafHash,LeafEqual>;

        struct Plan
        {
            Request request;
            Limits limits;
            Statistics stats;
            Index3 rootCounts{};
            std::size_t leafLimit = 0;
        };

        inline Limits Bounded(Limits limits) noexcept
        {
            const Limits hard{};
            return {(std::min)(hard.maxLeaves,limits.maxLeaves), (std::min)(hard.maxTetrahedra,limits.maxTetrahedra),
                    (std::min)(hard.maxRefineCalls,limits.maxRefineCalls),
                    (std::min)(hard.maxCoverageVisits,limits.maxCoverageVisits),
                    (std::min)(hard.maxNeighborLookups,limits.maxNeighborLookups), (std::min)(hard.maxFoci,limits.maxFoci)};
        }

        inline std::int64_t Width(std::uint32_t lod) noexcept { return std::int64_t{1} << lod; }

        inline bool ValidIndex(std::int64_t n) noexcept
        {
            return n >= -PlanetField::Lattice::MaxIndex && n <= PlanetField::Lattice::MaxIndex;
        }

        inline bool ValidBox(Index3 min, Index3 max) noexcept
        {
            for (unsigned a=0; a!=3; ++a)
                if (!ValidIndex(Axis(min,a)) || !ValidIndex(Axis(max,a)) || Axis(min,a)>=Axis(max,a))
                    return false;
            return true;
        }

        inline Status Init(Plan& plan)
        {
            const auto& r=plan.request;
            if (r.rootLod>=52u || r.minLod>r.rootLod || r.rootLod-r.minLod>MaxLodSpan ||
                !ValidBox(r.min,r.max))
                return Status::InvalidRequest;
            const auto width=Width(r.rootLod);
            for (unsigned a=0; a!=3; ++a)
            {
                const auto min=Axis(r.min,a), max=Axis(r.max,a), phase=Axis(r.phase,a);
                if (!ValidIndex(phase) || ((min-phase)%width) || ((max-phase)%width))
                    return Status::InvalidRequest;
                SetAxis(plan.rootCounts,a,(max-min)/width);
            }
            plan.leafLimit=(std::min)(plan.limits.maxLeaves,plan.limits.maxTetrahedra/6u);
            std::size_t total=1;
            for (unsigned a=0; a!=3; ++a)
            {
                const auto n=static_cast<std::uint64_t>(Axis(plan.rootCounts,a));
                if (n>plan.leafLimit/total)
                    return Status::LimitExceeded;
                total*=static_cast<std::size_t>(n);
            }
            return Status::Ok;
        }

        inline bool InBox(const Request& r, Index3 point) noexcept
        {
            for (unsigned a=0;a!=3;++a)
                if (Axis(point,a)<Axis(r.min,a) || Axis(point,a)>=Axis(r.max,a))
                    return false;
            return true;
        }

        inline bool ValidLeaf(const Request& r, const Leaf& cell) noexcept
        {
            if (cell.lod<r.minLod || cell.lod>r.rootLod || !InBox(r,cell.origin))
                return false;
            const auto width=Width(cell.lod);
            for (unsigned a=0;a!=3;++a)
                if (Axis(cell.origin,a)>Axis(r.max,a)-width ||
                    (Axis(cell.origin,a)-Axis(r.phase,a))%width)
                    return false;
            return true;
        }

        inline Index3 AlignedLower(Index3 p,Index3 phase,std::int64_t size) noexcept
        {
            // Floor division in the shared lattice. Valid input endpoints
            // leave signed headroom for these differences and 1-quantum probes.
            for (unsigned a=0;a!=3;++a)
            {
                const auto r=(Axis(p,a)-Axis(phase,a))%size;
                SetAxis(p,a,Axis(p,a)-(r<0 ? r+size : r));
            }
            return p;
        }

        template<class Apply>
        Status Roots(const Plan& plan,const Apply& apply)
        {
            const auto width=Width(plan.request.rootLod);
            for (std::int64_t z=0;z!=plan.rootCounts.z;++z)
                for (std::int64_t y=0;y!=plan.rootCounts.y;++y)
                    for (std::int64_t x=0;x!=plan.rootCounts.x;++x)
                    {
                        const auto status=apply(Leaf{Add(plan.request.min,{x*width,y*width,z*width}),
                                                     plan.request.rootLod});
                        if (status!=Status::Ok)
                            return status;
                    }
            return Status::Ok;
        }

        inline Leaf Child(const Leaf& parent,unsigned child) noexcept
        {
            const auto h=Width(parent.lod-1);
            return {Add(parent.origin,{h*(child&1u),h*((child>>1)&1u),h*((child>>2)&1u)}),parent.lod-1};
        }

        template<class Predicate>
        Status RequestedSplit(Plan& plan, Leaves& leaves,const Leaf& leaf,Predicate& refine)
        {
            if (leaf.lod>plan.request.minLod)
            {
                if (plan.stats.refineCalls>=plan.limits.maxRefineCalls)
                    return Status::LimitExceeded;
                ++plan.stats.refineCalls;
                if (refine(leaf))
                {
                    ++plan.stats.requestedSplits;
                    for(unsigned i=0;i!=8;++i)
                    {
                        const auto status=RequestedSplit(plan,leaves,Child(leaf,i),refine);
                        if (status!=Status::Ok) return status;
                    }
                    return Status::Ok;
                }
            }
            if (leaves.size()>=plan.leafLimit)
                return Status::LimitExceeded;
            return leaves.insert(leaf).second ? Status::Ok : Status::InvalidCut;
        }

        inline Status Cover(Plan& plan,const Leaves& leaves,const Leaf& candidate,std::size_t& seen)
        {
            if (plan.stats.coverageVisits>=plan.limits.maxCoverageVisits)
                return Status::LimitExceeded;
            ++plan.stats.coverageVisits;
            if (leaves.find(candidate)!=leaves.end())
            {
                ++seen;
                return Status::Ok;
            }
            if (candidate.lod==plan.request.minLod)
                return Status::InvalidCut; // A hole.
            for (unsigned i=0;i!=8;++i)
            {
                const auto status=Cover(plan,leaves,Child(candidate,i),seen);
                if (status!=Status::Ok)
                    return status;
            }
            return Status::Ok;
        }

        inline Status Lookup(Plan& plan,const Leaves& leaves,const Leaf& leaf,bool& found)
        {
            if (plan.stats.neighborLookups>=plan.limits.maxNeighborLookups)
                return Status::LimitExceeded;
            ++plan.stats.neighborLookups;
            found=leaves.find(leaf)!=leaves.end();
            return Status::Ok;
        }

        template<class OnTooCoarse>
        Status CheckStrongNeighbors(Plan& plan,const Leaves& leaves,const Leaf& fine,OnTooCoarse&& onTooCoarse)
        {
            if (fine.lod+2u>plan.request.rootLod)
                return Status::Ok;
            // A larger aligned cube touching this cube contains at least one
            // of the probes just beyond its face, edge, or corner. On the
            // remaining axes it covers the entire interval of the fine cube.
            const std::int64_t d[3]={-1,0,Width(fine.lod)};
            for (unsigned z=0;z!=3;++z) for (unsigned y=0;y!=3;++y) for (unsigned x=0;x!=3;++x)
            {
                if (x==1 && y==1 && z==1) continue;
                const auto p=Add(fine.origin,{d[x],d[y],d[z]});
                if (!InBox(plan.request,p)) continue;
                // Splitting a too-coarse leaf can leave a still-too-coarse
                // child on this same contact. Check descending to the limit.
                for (std::uint32_t lod=plan.request.rootLod;lod>=fine.lod+2u;--lod)
                {
                    const Leaf coarse{AlignedLower(p,plan.request.phase,Width(lod)),lod};
                    bool found=false;
                    const auto look=Lookup(plan,leaves,coarse,found);
                    if (look!=Status::Ok) return look;
                    if (!found) continue;
                    const auto resolved=onTooCoarse(coarse);
                    if (resolved!=Status::Ok) return resolved;
                }
            }
            return Status::Ok;
        }

        inline Status Balance(Plan& plan,Leaves& leaves)
        {
            std::vector<Leaf> queue(leaves.begin(),leaves.end());
            std::sort(queue.begin(),queue.end(),Before);
            for (std::size_t i=0;i!=queue.size();++i)
            {
                const Leaf fine=queue[i]; // The callback can grow and reallocate queue.
                if (leaves.find(fine)==leaves.end()) continue;
                const auto split=[&](const Leaf& coarse){
                    if (plan.leafLimit-leaves.size()<7u)
                        return Status::LimitExceeded;
                    leaves.erase(coarse);
                    for(unsigned k=0;k!=8;++k)
                    {
                        const auto child=Child(coarse,k);
                        if (!leaves.insert(child).second) return Status::InvalidCut;
                        queue.push_back(child); // Only new leaves can introduce a coarser contact.
                    }
                    ++plan.stats.balanceSplits;
                    return Status::Ok;
                };
                const auto status=CheckStrongNeighbors(plan,leaves,fine,split);
                if (status!=Status::Ok)
                    return status;
            }
            return Status::Ok;
        }

        inline Status Masks(Plan& plan,const Leaves& leaves,PlanetTransition::Cell& cell)
        {
            using namespace PlanetTransition;
            if (cell.lod==plan.request.minLod)
                return Status::Ok;
            const auto size=Width(cell.lod),h=size/2;
            for(unsigned axis=0;axis!=3;++axis)
            {
                const unsigned u=(axis+1)%3,v=(axis+2)%3;
                for(unsigned side=0;side!=2;++side)
                {
                    unsigned fine=0;
                    for(unsigned j=0;j!=2;++j) for(unsigned k=0;k!=2;++k)
                    {
                        auto peer=cell.origin;
                        SetAxis(peer,axis,Axis(peer,axis)+(side?size:-h));
                        SetAxis(peer,u,Axis(peer,u)+h*j);
                        SetAxis(peer,v,Axis(peer,v)+h*k);
                        if (!InBox(plan.request,peer)) continue;
                        bool found=false;
                        const auto status=Lookup(plan,leaves,{peer,cell.lod-1},found);
                        if (status!=Status::Ok) return status;
                        fine += found ? 1u : 0u;
                    }
                    if (fine!=0 && fine!=4)
                        return Status::InvalidCut;
                    if (fine==4)
                    {
                        cell.fineFaces |= FaceBit(axis,side);
                        ++plan.stats.mixedFaces;
                    }
                }
                for(unsigned sideU=0;sideU!=2;++sideU) for(unsigned sideV=0;sideV!=2;++sideV)
                {
                    bool split=false;
                    // The two half-intervals along the edge and four angular
                    // sectors all use the same absolute lattice edge key.
                    for(unsigned half=0;half!=2 && !split;++half)
                        for(int j=-1;j<=0 && !split;++j)
                            for(int k=-1;k<=0 && !split;++k)
                            {
                                auto p=cell.origin;
                                SetAxis(p,axis,Axis(p,axis)+h*half);
                                SetAxis(p,u,Axis(p,u)+size*sideU+j);
                                SetAxis(p,v,Axis(p,v)+size*sideV+k);
                                if (!InBox(plan.request,p)) continue;
                                const Leaf fine{AlignedLower(p,plan.request.phase,h),cell.lod-1};
                                const auto status=Lookup(plan,leaves,fine,split);
                                if (status!=Status::Ok) return status;
                            }
                    if (split)
                        cell.splitEdges |= EdgeBit(axis,sideU,sideV);
                }
            }
            plan.stats.edgeOnlyCells += cell.splitEdges!=0 && cell.fineFaces==0 ? 1u : 0u;
            return Status::Ok;
        }

        inline Status Finalize(Plan& plan,const Leaves& leaves,Result& out)
        {
            std::size_t seen=0;
            const auto coverage=Roots(plan,[&](const Leaf& leaf){return Cover(plan,leaves,leaf,seen);});
            if (coverage!=Status::Ok)
                return coverage;
            if (seen!=leaves.size())
                return Status::InvalidCut; // Hidden/overlapping leaf under a larger leaf.

            std::vector<Leaf> sorted(leaves.begin(),leaves.end());
            std::sort(sorted.begin(),sorted.end(),Before);
            Result complete;
            complete.cells.reserve(sorted.size());
            std::array<PlanetTransition::Tetrahedron,PlanetTransition::MaxTetrahedra> temporary{};
            for (const auto& leaf:sorted)
            {
                const auto balanced=CheckStrongNeighbors(plan,leaves,leaf,[](const Leaf&){return Status::InvalidCut;});
                if (balanced!=Status::Ok)
                    return balanced;
                PlanetTransition::Cell cell{leaf.origin,plan.request.phase,leaf.lod};
                if (leaf.lod>plan.request.minLod)
                {
                    const auto masks=Masks(plan,leaves,cell);
                    if (masks!=Status::Ok)
                        return masks;
                }
                std::size_t tets=0;
                if (PlanetTransition::Build(cell,temporary.data(),temporary.size(),tets)!=PlanetTransition::Status::Ok)
                    return Status::InvalidCut;
                if (tets>plan.limits.maxTetrahedra-plan.stats.tetrahedra)
                    return Status::LimitExceeded;
                plan.stats.tetrahedra+=static_cast<std::uint32_t>(tets);
                complete.cells.push_back(cell);
            }
            complete.stats=plan.stats;
            out=std::move(complete);
            return Status::Ok;
        }

        inline bool Intersects(const Leaf& leaf, const Focus& focus) noexcept
        {
            const auto w=Width(leaf.lod);
            for (unsigned axis=0;axis!=3;++axis)
                if (Axis(leaf.origin,axis)>=Axis(focus.max,axis) || Axis(leaf.origin,axis)+w<=Axis(focus.min,axis))
                    return false;
            return true;
        }
    }

    // Called once for each inspected, splittable cell in deterministic DFS
    // order. The balancing phase never re-enters the refinement predicate.
    // The previous result remains unchanged even after a partially planned cut.
    template<class Predicate>
    Status Build(const Request& request,Predicate&& needsRefinement,Result& out,Limits limits={})
    {
        Detail::Plan plan{request,Detail::Bounded(limits),{}, {},0};
        const auto initial=Detail::Init(plan);
        if (initial!=Status::Ok)
            return initial;
        try
        {
            Detail::Leaves leaves;
            const auto requested=Detail::Roots(plan,[&](const Leaf& leaf){
                return Detail::RequestedSplit(plan,leaves,leaf,needsRefinement);
            });
            if (requested!=Status::Ok)
                return requested;
            const auto balanced=Detail::Balance(plan,leaves);
            return balanced==Status::Ok ? Detail::Finalize(plan,leaves,out) : balanced;
        }
        catch (const std::bad_alloc&) { return Status::LimitExceeded; }
        catch (const std::length_error&) { return Status::LimitExceeded; }
        catch (...) { return Status::RefineFailed; }
    }

    inline Status Build(const Request& request,const Focus* foci,std::size_t count,Result& out,Limits limits={})
    {
        if (count>Detail::Bounded(limits).maxFoci)
            return Status::LimitExceeded;
        if (count && !foci)
            return Status::InvalidRequest;
        for (std::size_t i=0;i!=count;++i)
            if (!Detail::ValidBox(foci[i].min,foci[i].max) || foci[i].targetLod<request.minLod ||
                foci[i].targetLod>request.rootLod)
                return Status::InvalidRequest;

        return Build(request,[&](const Leaf& leaf){
            for (std::size_t i=0;i!=count;++i)
                if (leaf.lod>foci[i].targetLod && Detail::Intersects(leaf,foci[i]))
                    return true;
            return false;
        },out,limits);
    }

    // For externally generated leaves: validate an already balanced full box
    // and deterministically regenerate all face/edge masks. No rebalancing
    // hides an invalid cut, and input order never determines boundary topology.
    inline Status Decorate(const Request& request,const Leaf* input,std::size_t count,Result& out,Limits limits={})
    {
        Detail::Plan plan{request,Detail::Bounded(limits),{}, {},0};
        const auto initial=Detail::Init(plan);
        if (initial!=Status::Ok)
            return initial;
        if (!input || !count)
            return Status::InvalidCut;
        if (count>plan.leafLimit)
            return Status::LimitExceeded;

        try
        {
            Detail::Leaves leaves;
            for (std::size_t i=0;i!=count;++i)
                if (!Detail::ValidLeaf(request,input[i]) || !leaves.insert(input[i]).second)
                    return Status::InvalidCut;
            return Detail::Finalize(plan,leaves,out);
        }
        catch (const std::bad_alloc&) { return Status::LimitExceeded; }
        catch (const std::length_error&) { return Status::LimitExceeded; }
    }
}
