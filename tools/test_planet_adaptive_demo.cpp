// Portable production bake + CPU render-vertex bridge test. From repository root:
// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Itools/field_mesh_bridge_cpu_test/stubs -Isource tools/test_planet_adaptive_demo.cpp -o /tmp/test_planet_adaptive_demo
#include "rendering/field/fieldmeshbridge.h"
#include "rendering/field/planetadaptivedemo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace D = UnifiedField::PlanetAdaptiveDemo;
namespace A = UnifiedField::PlanetAdaptiveSurface;
namespace T = UnifiedField::PlanetTransition;

using Key = std::array<std::int64_t,3>;
using Point = std::array<float,3>;
using Edge = std::array<Point,2>;
using CellBox = std::array<float,4>;
using Faces = std::map<std::pair<unsigned,float>,std::vector<CellBox>>;

static unsigned checks = 0;
static void Check(bool condition,int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr,"planet_adaptive_demo: failure at line %d\n",line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(x) Check((x),__LINE__)

static Key KeyOf(T::Index3 p) {return {p.x,p.y,p.z};}
static Point Position(const Vertex& v) {return {v.Pos.x,v.Pos.y,v.Pos.z};}

static void ValidateCut(const std::vector<T::Cell>& cells,const D::CutStatistics& stats)
{
    std::set<Key> fine,coarse;
    std::map<Key,unsigned> fineParents;
    for (const auto& cell:cells)
    {
        const auto p=KeyOf(cell.origin);
        CHECK((KeyOf(cell.phase)==Key{0,0,0}));
        for (const auto v:p) CHECK(v>=D::MinIndex && v<D::MaxIndex);
        CHECK(cell.lod==0 || cell.lod==1);
        if (cell.lod==0)
        {
            CHECK(fine.insert(p).second);
            auto parent=p;
            for (auto& x:parent) if (x%2) --x;
            ++fineParents[parent];
        }
        else
        {
            CHECK(p[0]%2==0 && p[1]%2==0 && p[2]%2==0);
            CHECK(coarse.insert(p).second);
        }
    }
    CHECK(!fine.empty() && !coarse.empty() && fineParents.size()==stats.refinedParents);
    CHECK(coarse.size()+fineParents.size()==stats.coarseParents);
    for(const auto& entry:fineParents) CHECK(entry.second==8 && !coarse.count(entry.first));

    std::set<std::array<Key,2>> globallySplitEdges;
    for (const auto& entry:fineParents)
        for (unsigned axis=0;axis!=3;++axis)
            for (unsigned u=0;u!=2;++u) for (unsigned v=0;v!=2;++v)
            {
                auto a=entry.first;
                a[(axis+1u)%3u]+=2*u;
                a[(axis+2u)%3u]+=2*v;
                auto b=a;
                b[axis]+=2;
                globallySplitEdges.insert({a,b});
            }

    unsigned edgeOnly=0;
    unsigned transitions=0;
    unsigned interfaces=0;
    for(const auto& cell:cells)
    {
        if (!cell.lod)
        {
            CHECK(cell.splitEdges==0 && cell.fineFaces==0);
            continue;
        }
        const auto p=KeyOf(cell.origin);
        transitions += cell.splitEdges != 0 ? 1u : 0u;
        edgeOnly += cell.splitEdges != 0 && cell.fineFaces==0 ? 1u : 0u;
        for(unsigned axis=0;axis!=3;++axis)
        {
            for(unsigned side=0;side!=2;++side)
            {
                unsigned adjacentFine=0;
                for(unsigned u=0;u!=2;++u) for(unsigned v=0;v!=2;++v)
                {
                    auto adjacent=p;
                    adjacent[axis]+=side ? 2 : -1;
                    adjacent[(axis+1u)%3u]+=u;
                    adjacent[(axis+2u)%3u]+=v;
                    adjacentFine += static_cast<unsigned>(fine.count(adjacent));
                }
                CHECK(adjacentFine==0 || adjacentFine==4);
                CHECK((cell.fineFaces&T::FaceBit(axis,side)) != 0 ? adjacentFine==4 : adjacentFine==0);
                interfaces += adjacentFine==4 ? 1u : 0u;
            }
            for(unsigned u=0;u!=2;++u) for(unsigned v=0;v!=2;++v)
            {
                auto a=p;
                a[(axis+1u)%3u]+=2*u;
                a[(axis+2u)%3u]+=2*v;
                auto b=a;
                b[axis]+=2;
                CHECK(((cell.splitEdges&T::EdgeBit(axis,u,v))!=0) == (globallySplitEdges.count({a,b})!=0));
            }
        }
    }
    CHECK(edgeOnly>0 && transitions==stats.transitionCells && interfaces==stats.fineInterfaceFaces);
    std::printf("Asteroid cut: %zu leaves (%zu fine), %u mixed faces, %u edge-only cells\n",
                cells.size(),fine.size(),interfaces,edgeOnly);
}

static Faces MixedFaces(const std::vector<T::Cell>& cells)
{
    Faces faces;
    for (const auto& cell:cells)
    {
        const auto p=KeyOf(cell.origin);
        const auto global=[&](unsigned i,int offset) {
            return static_cast<float>(static_cast<double>(p[i]+offset)*D::FinestSpacing);
        };
        for(unsigned axis=0;axis!=3;++axis) for(unsigned side=0;side!=2;++side)
            if(cell.fineFaces&T::FaceBit(axis,side))
            {
                const auto u=(axis+1u)%3u,v=(axis+2u)%3u;
                faces[{axis,global(axis,side ? 2 : 0)}].push_back({global(u,0),global(v,0),global(u,2),global(v,2)});
            }
    }
    return faces;
}

static void CheckWatertight(const A::Result& result,const std::vector<Vertex>& triangles,const Faces& seams)
{
    std::set<Point> vertices;
    std::map<Edge,std::array<unsigned,2>> directed;
    std::map<Point,std::set<Point>> neighbors;
    std::map<Point,std::vector<Edge>> vertexLinks;
    CHECK(triangles.size()==result.mesh.indices.size());
    for(std::size_t first=0;first!=triangles.size();first+=3)
    {
        const Point p[3]={Position(triangles[first]),Position(triangles[first+1]),Position(triangles[first+2])};
        const float ux=p[1][0]-p[0][0],uy=p[1][1]-p[0][1],uz=p[1][2]-p[0][2];
        const float vx=p[2][0]-p[0][0],vy=p[2][1]-p[0][1],vz=p[2][2]-p[0][2];
        CHECK(uy*vz-uz*vy!=0 || uz*vx-ux*vz!=0 || ux*vy-uy*vx!=0);
        for(unsigned i=0;i!=3;++i)
        {
            const auto& a=p[i]; const auto& b=p[(i+1)%3];
            CHECK(a!=b);
            vertices.insert(a);
            vertexLinks[a].push_back({b,p[(i+2)%3]});
            const auto& n=triangles[first+i].Normal;
            CHECK(std::abs(n.x*n.x+n.y*n.y+n.z*n.z-1.0f)<1e-5f);
            neighbors[a].insert(b);
            neighbors[b].insert(a);
            if (a<b) ++directed[{a,b}][0]; else ++directed[{b,a}][1];
        }
    }

    CHECK(vertices.size()==result.mesh.vertices.size());
    std::array<unsigned,3> seamEdges{};
    for(const auto& e:directed)
    {
        CHECK((e.second==std::array<unsigned,2>{1,1}));
        const auto& a=e.first[0]; const auto& b=e.first[1];
        for(unsigned k=0;k!=3;++k)
        {
            if (a[k]!=b[k]) continue;
            const auto row=seams.find({k,a[k]});
            if (row==seams.end()) continue;
            const auto u=(k+1u)%3u,v=(k+2u)%3u;
            const auto within=[&](const CellBox& r,const Point& p){
                return r[0]<=p[u] && r[1]<=p[v] && r[2]>=p[u] && r[3]>=p[v];
            };
            if(std::any_of(row->second.begin(),row->second.end(),[&](const CellBox& r){return within(r,a)&&within(r,b);}))
                ++seamEdges[k];
        }
    }
    for (const auto count:seamEdges) CHECK(count>0);

    std::set<Point> neighborsReached;
    std::vector<Point> queue{*vertices.begin()};
    for(std::size_t i=0;i!=queue.size();++i)
    {
        const Point p=queue[i];
        if (!neighborsReached.insert(p).second) continue;
        for(const auto& q:neighbors.at(p))
            if (!neighborsReached.count(q)) queue.push_back(q);
    }
    CHECK(neighborsReached.size()==vertices.size());
    for (const auto& item:vertexLinks)
    {
        // Edge incidence alone misses some pinch points. Verify that the link
        // of each welded vertex is one cycle, not several disconnected rings.
        std::map<Point,std::set<Point>> link;
        for (const auto& e:item.second)
        {
            CHECK(link[e[0]].insert(e[1]).second);
            CHECK(link[e[1]].insert(e[0]).second);
        }
        for (const auto& node:link) CHECK(node.second.size()==2);
        const auto start=link.begin()->first;
        auto previous=start;
        auto next=*link.begin()->second.begin();
        std::size_t visited=1;
        while (next!=start)
        {
            CHECK(visited<link.size());
            const auto& ring=link.at(next);
            const auto following=*ring.begin()==previous ? *ring.rbegin() : *ring.begin();
            previous=next;
            next=following;
            ++visited;
        }
        CHECK(visited==link.size());
    }
    const auto euler=static_cast<long long>(vertices.size())-static_cast<long long>(directed.size())+
                     static_cast<long long>(triangles.size()/3u);
    CHECK(euler==0); // Connected, closed asteroid surface with one through tunnel.
    const auto bytes=triangles.size()*sizeof(Vertex);
    CHECK(bytes<=D::MaxExpandedBytes);
    std::printf("Asteroid mesh: %zu vertices, %zu triangles, %zu paired edges, "
                "%u/%u/%u mixed X/Y/Z seam edges, %zu B expanded VB, Euler=%lld\n",
                vertices.size(),triangles.size()/3u,directed.size(),
                seamEdges[0],seamEdges[1],seamEdges[2],bytes,euler);
}

static void CheckArt()
{
    const auto positiveAlong=[&](UnifiedField::Vec3 a,UnifiedField::Vec3 b){
        for(unsigned i=0;i<=20;++i)
        {
            const double t=i/20.0;
            CHECK(D::Evaluate({a.x+(b.x-a.x)*t,a.y+(b.y-a.y)*t,a.z+(b.z-a.z)*t})>0.22);
        }
    };
    positiveAlong({-1.98,0.095,-0.43},{-0.16,-0.11,0.065});
    positiveAlong({-0.16,-0.11,0.065},{1.98,0.17,0.51});
    CHECK(D::Evaluate({0,-0.55,0.70}) < -0.1);
    CHECK(D::Evaluate({0.04,-0.87,0.1}) < -0.15);

    // Compare a point on the bowl axis to its rim at the same normalized
    // radius. This checks real depression rather than a surface label.
    using namespace D::Detail;
    const auto atBody=[](UnifiedField::Vec3 q) {
        return UnifiedField::Vec3{Centre.x+radii.x*q.x,Centre.y+radii.y*q.y,Centre.z+radii.z*q.z};
    };
    const double w=0.37;
    const double cs=std::cos(w), sn=std::sin(w);
    const double s=std::sqrt(craterDirection.y*craterDirection.y+craterDirection.x*craterDirection.x);
    const UnifiedField::Vec3 rim{cs*craterDirection.x+sn*craterDirection.y/s,
                                 cs*craterDirection.y-sn*craterDirection.x/s,
                                 cs*craterDirection.z};
    CHECK(D::Evaluate(atBody(craterDirection))-D::Evaluate(atBody(rim))>0.15);
}

int main()
{
    static_assert(sizeof(Vertex)==D::ExpandedVertexBytes);
    static_assert(D::MaxExpandedBytes==FieldMeshBridge::TriangleListByteBudget);
    D::CutStatistics cutStats,bakeStats;
    std::vector<T::Cell> cells;
    CHECK(D::MakeCut(cells,cutStats)==A::Status::Ok);
    ValidateCut(cells,cutStats);
    CheckArt();
    A::Result result;
    CHECK(D::Build(result,&bakeStats)==A::Status::Ok);
    CHECK(bakeStats.refinedParents==cutStats.refinedParents && bakeStats.fineInterfaceFaces==cutStats.fineInterfaceFaces);
    CHECK(result.origin.x==0.0 && result.origin.y==0.0 && result.origin.z==0.0);
    std::vector<Vertex> triangles;
    CHECK(FieldMeshBridge::Expand(result.mesh,triangles));
    CHECK(!triangles.empty());
    CheckWatertight(result,triangles,MixedFaces(cells));
    std::printf("planet_adaptive_demo: %u checks passed\n",checks);
}
