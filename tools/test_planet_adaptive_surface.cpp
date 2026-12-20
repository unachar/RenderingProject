// From repository root: c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic
// tools/test_planet_adaptive_surface.cpp -o /tmp/test_planet_adaptive_surface
#include "../source/rendering/field/planetadaptivesurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <vector>

namespace U = UnifiedField;
namespace A = U::PlanetAdaptiveSurface;
namespace T = U::PlanetTransition;
using Point = std::array<std::int64_t,3>;
using Edge = std::array<Point,2>;
using Cells = std::vector<T::Cell>;
using F = FieldSurface::Vec3;

static unsigned checks = 0;
static void Check(bool condition, int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr,"planet_adaptive_surface: failed line %d\n",line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(x) Check((x), __LINE__)

static T::Index3 Add(Point p, T::Index3 phase)
{
    return {p[0]+phase.x,p[1]+phase.y,p[2]+phase.z};
}
static std::array<Point,6> const centerNeighbors{{{0,1,1},{2,1,1},{1,0,1},{1,2,1},{1,1,0},{1,1,2}}};

static Edge EdgeKey(Point coarse, unsigned axis, unsigned u, unsigned v)
{
    Point a{2*coarse[0],2*coarse[1],2*coarse[2]};
    a[(axis+1u)%3u] += 2u*u;
    a[(axis+2u)%3u] += 2u*v;
    auto b=a;
    b[axis]+=2;
    return {a,b};
}

static Cells Cut(const std::set<Point>& refined, T::Index3 phase = {}, bool propagate = true)
{
    std::set<Edge> split;
    for (const auto& p:refined)
        for(unsigned axis=0;axis!=3;++axis)
            for(unsigned u=0;u!=2;++u)
                for(unsigned v=0;v!=2;++v)
                    split.insert(EdgeKey(p,axis,u,v));

    Cells cells;
    for(std::int64_t x=0;x!=3;++x) for(std::int64_t y=0;y!=3;++y) for(std::int64_t z=0;z!=3;++z)
    {
        const Point coarse{x,y,z};
        if (refined.count(coarse))
        {
            for(std::int64_t i=0;i!=2;++i) for(std::int64_t j=0;j!=2;++j) for(std::int64_t k=0;k!=2;++k)
                cells.push_back({Add({2*x+i,2*y+j,2*z+k},phase),phase,0});
            continue;
        }
        std::uint8_t faces=0;
        std::uint16_t edges=0;
        for(unsigned axis=0;axis!=3;++axis)
        {
            for(unsigned side=0;side!=2;++side)
            {
                auto next=coarse;
                next[axis]+=side ? 1 : -1;
                if (refined.count(next)) faces|=T::FaceBit(axis,side);
            }
            for(unsigned u=0;u!=2;++u) for(unsigned v=0;v!=2;++v)
                if (split.count(EdgeKey(coarse,axis,u,v))) edges|=T::EdgeBit(axis,u,v);
        }
        if (!propagate) edges=T::RequiredSplitEdges(faces);
        cells.push_back({Add({2*x,2*y,2*z},phase),phase,1,faces,edges});
    }
    return cells;
}

static A::Request Grid(T::Index3 phase={})
{
    return {phase,Add({6,6,6},phase),phase,{1.0},0.03125};
}

template<class Sample>
static A::Status Extract(const A::Request& r,const Cells& cut,const Sample& field,A::Result& out,A::Limits limits={})
{
    return A::Extract(r,cut.data(),cut.size(),field,out,limits);
}

static double Sphere(U::Vec3 p)
{
    const double x=p.x-2.9,y=p.y-3.1,z=p.z-3.0;
    return x*x+y*y+z*z-5.33;
}

static double Box(U::Vec3 p)
{
    return (std::max)({std::abs(p.x-3.0),std::abs(p.y-3.0),std::abs(p.z-3.0)})-2.0;
}

static F Sub(F a,F b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
static F Add(F a,F b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
static double Dot(F a,F b) {return a.x*b.x+a.y*b.y+a.z*b.z;}
static F Cross(F a,F b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}

static void CheckClosed(const FieldSurface::Mesh& m,F center,bool checkSphere)
{
    CHECK(!m.indices.empty() && m.indices.size()%3u==0 && !m.vertices.empty());
    std::set<std::array<double,3>> positions;
    std::map<std::array<unsigned,2>,std::array<int,2>> edges;
    std::vector<bool> referenced(m.vertices.size(),false);
    for (const auto& v:m.vertices)
    {
        CHECK(positions.insert({v.position.x,v.position.y,v.position.z}).second);
        CHECK(std::abs(Dot(v.normal,v.normal)-1.0)<1e-11);
        if(checkSphere)
        {
            const auto radial=Sub(v.position,center);
            CHECK(Dot(radial,v.normal)>0.99999*std::sqrt(Dot(radial,radial)));
        }
    }
    for(std::size_t i=0;i<m.indices.size();i+=3)
    {
        std::array<F,3> p{};
        for(unsigned j=0;j!=3;++j)
        {
            CHECK(m.indices[i+j]<m.vertices.size());
            referenced[m.indices[i+j]]=true;
            p[j]=m.vertices[m.indices[i+j]].position;
            const auto a=m.indices[i+j],b=m.indices[i+(j+1)%3];
            CHECK(a!=b);
            auto& edge=edges[{(std::min)(a,b),(std::max)(a,b)}];
            ++edge[0]; edge[1]+=a<b?1:-1;
        }
        const auto n=Cross(Sub(p[1],p[0]),Sub(p[2],p[0]));
        CHECK(Dot(n,n)>0.0);
        const auto q=Add(Add(Sub(p[0],center),Sub(p[1],center)),Sub(p[2],center));
        CHECK(Dot(n,q)>0.0);
    }
    for(const auto& item:edges) CHECK((item.second==std::array<int,2>{2,0}));
    CHECK(std::all_of(referenced.begin(),referenced.end(),[](bool yes){return yes;}));
}

static void MixedMeshes()
{
    A::Result result;
    unsigned configurations=0;
    for(unsigned mask=0;mask!=64;++mask)
    {
        std::set<Point> refined;
        for(unsigned i=0;i!=6;++i) if (mask&(1u<<i)) refined.insert(centerNeighbors[i]);
        const auto cut=Cut(refined);
        CHECK(Extract(Grid(),cut,Sphere,result)==A::Status::Ok);
        CheckClosed(result.mesh,{2.9,3.1,3.0},true);
        CHECK(result.tetrahedra>=6u*cut.size());
        CHECK(result.fieldCalls==result.latticeSamples+6u*result.mesh.vertices.size());
        CHECK(Extract(Grid(),cut,Box,result)==A::Status::Ok);
        CheckClosed(result.mesh,{3.0,3.0,3.0},false); // Whole exact-zero flat faces.
        ++configurations;
    }
    std::printf("planet_adaptive_surface: %u mixed configurations replayed for sphere and exact box\n",configurations);
}

static void ShiftedPhaseAndOrder()
{
    constexpr std::int64_t R=std::int64_t{1}<<30;
    const T::Index3 phase{R+13,-R+5,R-17};
    auto cut=Cut({{0,0,0},{2,2,2},{1,1,0}},phase);
    const auto req=Grid(phase);
    A::Result a,b;
    const auto sphere=[&](U::Vec3 p){
        return Sphere({p.x-static_cast<double>(phase.x),p.y-static_cast<double>(phase.y),
                       p.z-static_cast<double>(phase.z)});
    };
    CHECK(Extract(req,cut,sphere,a)==A::Status::Ok);
    CheckClosed(a.mesh,{2.9,3.1,3.0},true);
    CHECK(a.origin.x==static_cast<double>(phase.x) && a.origin.y==static_cast<double>(phase.y));
    std::reverse(cut.begin(),cut.end());
    CHECK(Extract(req,cut,sphere,b)==A::Status::Ok);
    CheckClosed(b.mesh,{2.9,3.1,3.0},true);
    const auto keyed=[](const FieldSurface::Mesh& mesh){
        std::set<std::array<double,6>> vertices;
        for(const auto& v:mesh.vertices)
            vertices.insert({v.position.x,v.position.y,v.position.z,v.normal.x,v.normal.y,v.normal.z});
        return vertices;
    };
    CHECK(keyed(a.mesh)==keyed(b.mesh));
    CHECK(a.mesh.indices.size()==b.mesh.indices.size());
}

static void Failures()
{
    auto cut=Cut({centerNeighbors[1]});
    A::Result result;
    unsigned calls=0;
    const auto sample=[&](U::Vec3 p){++calls;return Sphere(p);};
    CHECK(Extract(Grid(),cut,sample,result)==A::Status::Ok);
    const auto vertices=result.mesh.vertices.size(),indices=result.mesh.indices.size();
    const auto tetrahedra=result.tetrahedra,lattice=result.latticeSamples,fieldCalls=result.fieldCalls;
    const auto sentinel=[&]{
        CHECK(result.mesh.vertices.size()==vertices && result.mesh.indices.size()==indices);
        CHECK(result.tetrahedra==tetrahedra && result.latticeSamples==lattice && result.fieldCalls==fieldCalls);
    };
    calls=0;
    CHECK(Extract(Grid(),Cut({centerNeighbors[1]}, {}, false),sample,result)==A::Status::InvalidCut);
    CHECK(calls==0);
    sentinel();
    auto broken=cut; // Duplicate and missing cell must not show up as a partial mesh.
    broken.push_back(cut[0]);
    CHECK(Extract(Grid(),broken,sample,result)==A::Status::InvalidCut);
    broken=cut; broken.erase(broken.begin());
    CHECK(Extract(Grid(),broken,sample,result)==A::Status::InvalidCut);
    broken=cut; broken[0].phase.x+=1;
    CHECK(Extract(Grid(),broken,sample,result)==A::Status::InvalidCut);
    CHECK(calls==0);
    sentinel();

    A::Limits limits;
    limits.maxCells=1;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    limits={}; limits.maxTetrahedra=6;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    limits={}; limits.maxLatticeSamples=1;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    limits={}; limits.maxFieldCalls=lattice-1;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    CHECK(calls==0);
    sentinel();
    limits={}; limits.maxFieldCalls=lattice+3;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    CHECK(calls==lattice+3);
    sentinel();
    limits={}; limits.maxVertices=2;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    limits={}; limits.maxTriangles=1;
    CHECK(Extract(Grid(),cut,sample,result,limits)==A::Status::LimitExceeded);
    sentinel();

    CHECK(Extract(Grid(),cut,[](U::Vec3 p){return p.x-0.0;},result)==A::Status::BoundaryNotOutside);
    CHECK(Extract(Grid(),cut,[](U::Vec3 p){return p.x-1.0;},result)==A::Status::BoundaryNotOutside);
    CHECK(Extract(Grid(),cut,[](U::Vec3){return std::numeric_limits<double>::quiet_NaN();},result)==A::Status::InvalidSample);
    CHECK(Extract(Grid(),cut,[](U::Vec3)->double{throw std::runtime_error("test");},result)==A::Status::InvalidSample);
    sentinel();

    // Valid sample coordinates, unrepresentable default normal step at the absolute position.
    const T::Index3 distant{std::int64_t{1}<<51,0,0};
    auto unsupported=Grid(distant); unsupported.normalStepMetres=0;
    calls=0;
    CHECK(Extract(unsupported,Cut({centerNeighbors[1]},distant),sample,result)==A::Status::InvalidCut);
    CHECK(calls==0);
    sentinel();
    CHECK(Extract(Grid(),cut,[](U::Vec3){return 1.0;},result)==A::Status::Ok);
    CHECK(result.mesh.vertices.empty() && result.mesh.indices.empty() && result.fieldCalls==result.latticeSamples);
}

static void StrongCornerBalance()
{
    // The direct balance check cannot be fooled by a corner-only four-to-one
    // contact, even if no face belongs to both cells.
    Cells touching{{{0,0,0},{},2},{{4,4,4},{},0}};
    A::Detail::CellLookup owners;
    owners.emplace(A::Detail::CellKey{{0,0,0},2});
    owners.emplace(A::Detail::CellKey{{4,4,4},0});
    CHECK(!A::Detail::ValidateBalanceAndMasks(touching.data(),touching.size(),owners,5u));
    owners.erase(A::Detail::CellKey{{4,4,4},0});
    touching[1].origin.x=5; // Now separated in X.
    owners.emplace(A::Detail::CellKey{{5,4,4},0});
    CHECK(A::Detail::ValidateBalanceAndMasks(touching.data(),touching.size(),owners,5u));
}

int main()
{
    MixedMeshes();
    ShiftedPhaseAndOrder();
    Failures();
    StrongCornerBalance();
    std::printf("planet_adaptive_surface: %u checks passed\n",checks);
}
