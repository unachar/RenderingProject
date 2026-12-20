#pragma once

#include "planetmultifacecut.h"
#include "planetnestedearth.h"

namespace UnifiedField::PlanetMultiFaceEarth
{
    using Status=PlanetClosedEarth::Status;
    using Face=PlanetClosedEarth::Face;
    using Result=PlanetNestedEarth::Result;
    using Limits=PlanetNestedEarth::Limits;
    struct Request
    {
        unsigned coarseCells=16, levels=8;
        Vec3 direction{0,0,-1};
        std::uint32_t seed=PlanetPreviewGeometry::EarthSurfaceWindow.seed;
        Limits limits{24576,12290,3u*24576u*PlanetClosedEarth::ExpandedVertexBytes,5u*12290u};
    };

    namespace Detail
    {
        using Key=PlanetClosedEarth::Detail::K;
        struct Arc
        {
            std::uint32_t cell=0;
            int lo=0,hi=0;
            unsigned edge=0;
        };
        struct Line { std::array<std::vector<Arc>,2> directed; };

        // Compare oriented intervals on the EXACT same 3D lattice line. Each
        // interval's length must appear once on each side with opposite winding.
        // Reject invalid/T-junction cases rather than publishing a partial globe.
        inline bool Balance(std::vector<Arc>& a,std::vector<Arc>& b,
                            std::vector<unsigned>& flags)
        {
            const auto less=[](Arc x,Arc y){return x.lo<y.lo;};
            std::sort(a.begin(),a.end(),less);
            std::sort(b.begin(),b.end(),less);
            if(a.empty()||b.empty())return false;
            const auto nonoverlap=[](const std::vector<Arc>& line)
            {
                for(std::size_t i=1;i<line.size();++i)
                    if(line[i-1].hi>line[i].lo)return false;
                return true;
            };
            if(!nonoverlap(a)||!nonoverlap(b))return false;
            std::size_t i=0,j=0;
            int u=a[0].lo,v=b[0].lo;
            while(i<a.size()&&j<b.size())
            {
                if(u!=v)return false;
                const int end=(std::min)(a[i].hi,b[j].hi);
                const int p=a[i].hi-a[i].lo,q=b[j].hi-b[j].lo;
                if(end<=u)return false;
                if(p==q)
                {
                    if(a[i].lo!=b[j].lo)return false;
                }
                else
                {
                    const Arc big=p>q?a[i]:b[j], fineArc=p>q?b[j]:a[i];
                    if((big.hi-big.lo)!=2*(fineArc.hi-fineArc.lo) ||
                       (fineArc.lo!=big.lo && fineArc.hi!=big.hi))return false;
                    flags[big.cell]|=1u<<big.edge;
                }
                if(end==a[i].hi){++i;u=i<a.size()?a[i].lo:end;}else u=end;
                if(end==b[j].hi){++j;v=j<b.size()?b[j].lo:end;}else v=end;
            }
            return i==a.size()&&j==b.size();
        }
    }

    // Bakes a closed cohort with a shared detail neighborhood that may straddle
    // two or three faces. This does not interpolate two successive cohorts or
    // publish a replacement automatically. Pack geometry with a relative origin.
    [[nodiscard]] inline Status Build(Result& output,const Request& req={})
    {
        using namespace Detail;
        try
        {
            std::vector<PlanetMultiFaceCut::Cell> cells;
            const auto selection=PlanetMultiFaceCut::Build(req.coarseCells,req.levels,req.direction,cells);
            if(selection!=PlanetMultiFaceCut::Status::Ok)
                return selection==PlanetMultiFaceCut::Status::InvalidInput ? Status::InvalidInput : Status::LimitExceeded;
            const int extent=static_cast<int>(req.coarseCells<<req.levels);
            const auto keys=[extent](const PlanetMultiFaceCut::Cell& c)
            {
                const auto get=[&](int u,int v){return PlanetClosedEarth::Detail::Key(c.face,extent,u,v);};
                return std::array<Key,4>{get(c.u,c.v),get(c.u+c.step,c.v),
                                         get(c.u+c.step,c.v+c.step),get(c.u,c.v+c.step)};
            };
            // Edge key: varying axis and the two fixed Cartesian coordinates.
            std::map<Key,Line> lines;
            for(std::uint32_t i=0;i<cells.size();++i)
            {
                const auto k=keys(cells[i]);
                for(unsigned e=0;e<4;++e)
                {
                    auto a=k[e];
                    const auto b=k[(e+1)%4];
                    const unsigned axis=a[0]!=b[0]?0:(a[1]!=b[1]?1:2);
                    const int qa=a[axis],qb=b[axis];
                    const Key line{static_cast<int>(axis),a[(axis+1)%3],a[(axis+2)%3]};
                    lines[line].directed[qa<qb?0:1].push_back({i,(std::min)(qa,qb),(std::max)(qa,qb),e});
                }
            }
            std::vector<unsigned> flags(cells.size(),0);
            for(auto& entry:lines)
            {
                auto& d=entry.second.directed;
                if(!Balance(d[0],d[1],flags))return Status::InvalidGeometry;
            }
            std::uint32_t tris=0;
            for(auto f:flags)
            {
                unsigned split=0;for(unsigned e=0;e<4;++e)split+=(f>>e)&1u;
                tris+=split?4+split:2;
            }
            const auto verts=tris/2+2;
            if(!tris || tris>req.limits.maxTriangles || verts>req.limits.maxVertices ||
               3u*std::size_t(tris)*PlanetClosedEarth::ExpandedVertexBytes>req.limits.maxExpandedBytes ||
               5u*verts>req.limits.maxReliefSamples)
                return Status::LimitExceeded;

            Result result;
            result.sceneCentre=PlanetPreviewGeometry::CentreScene();
            auto& m=result.mesh;
            m.vertices.reserve(verts);m.indices.reserve(3u*tris);result.vertexKeys.reserve(verts);
            std::map<Key,std::uint32_t> ids;
            const auto vertex=[&](const Key& key)
            {
                const auto [it,added]=ids.try_emplace(key,static_cast<std::uint32_t>(m.vertices.size()));
                if(added)
                {
                    m.vertices.push_back(PlanetClosedEarth::Detail::Sample(key,req.seed));
                    result.vertexKeys.push_back(key);
                }
                return it->second;
            };
            const auto tri=[&](const Key& a,const Key& b,const Key& c)
            {m.indices.push_back(vertex(a));m.indices.push_back(vertex(b));m.indices.push_back(vertex(c));};
            const auto mid=[](const Key& a,const Key& b){return Key{(a[0]+b[0])/2,(a[1]+b[1])/2,(a[2]+b[2])/2};};
            std::size_t i=0;
            for(unsigned face=0;face<6;++face)
            {
                auto& range=result.faces[face];
                range.firstIndex=static_cast<std::uint32_t>(m.indices.size());
                for(;i<cells.size()&&static_cast<unsigned>(cells[i].face)==face;++i)
                {
                    ++result.leavesPerLevel[cells[i].level];
                    const auto k=keys(cells[i]);const unsigned flag=flags[i];
                    if(!flag){tri(k[0],k[1],k[2]);tri(k[0],k[2],k[3]);continue;}
                    const Key center=mid(k[0],k[2]);
                    for(unsigned e=0;e<4;++e)
                    {
                        const auto& a=k[e];const auto& b=k[(e+1)%4];
                        if(flag&(1u<<e)){const Key mEdge=mid(a,b);tri(center,a,mEdge);tri(center,mEdge,b);}
                        else tri(center,a,b);
                    }
                }
                range.indexCount=static_cast<std::uint32_t>(m.indices.size()-range.firstIndex);
                if(!range.indexCount)return Status::InvalidGeometry;
            }
            if(i!=cells.size() || m.indices.size()!=3u*tris || m.vertices.size()!=verts)
                return Status::InvalidGeometry;
            for(const auto& a:m.vertices)
                if(!FieldSurface::detail::finite(a.position)||!(FieldSurface::detail::dot(a.normal,a.position)>0))
                    return Status::InvalidGeometry;
            output=std::move(result);
            return Status::Ok;
        }
        catch(const std::bad_alloc&){return Status::LimitExceeded;}
        catch(const std::length_error&){return Status::LimitExceeded;}
    }
}
