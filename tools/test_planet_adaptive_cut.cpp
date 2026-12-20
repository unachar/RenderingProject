// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic tools/test_planet_adaptive_cut.cpp -o /tmp/test_planet_adaptive_cut
#include "../source/rendering/field/planetadaptivecut.h"
#include "../source/rendering/field/planetadaptivesurface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <stdexcept>
#include <vector>

namespace C = UnifiedField::PlanetAdaptiveCut;
namespace A = UnifiedField::PlanetAdaptiveSurface;
namespace T = UnifiedField::PlanetTransition;
using Key = std::array<std::int64_t,3>;
using U = UnifiedField::Vec3;
using F = FieldSurface::Vec3;
static unsigned checks=0;

static void Check(bool condition,int line)
{
    ++checks;
    if (!condition)
    {
        std::fprintf(stderr,"planet_adaptive_cut: failed line %d\n",line);
        std::exit(EXIT_FAILURE);
    }
}
#define CHECK(x) Check((x),__LINE__)

static Key Keys(C::Index3 p) {return {p.x,p.y,p.z};}

static bool Same(const T::Cell& a,const T::Cell& b)
{
    return Keys(a.origin)==Keys(b.origin) && Keys(a.phase)==Keys(b.phase) && a.lod==b.lod &&
           a.splitEdges==b.splitEdges && a.fineFaces==b.fineFaces;
}
static bool SameTopology(const C::Result& a,const C::Result& b)
{
    return a.cells.size()==b.cells.size() && std::equal(a.cells.begin(),a.cells.end(),b.cells.begin(),Same);
}
static bool SameStats(const C::Statistics& a,const C::Statistics& b)
{
    return a.refineCalls==b.refineCalls && a.requestedSplits==b.requestedSplits && a.balanceSplits==b.balanceSplits &&
           a.coverageVisits==b.coverageVisits && a.neighborLookups==b.neighborLookups && a.tetrahedra==b.tetrahedra &&
           a.mixedFaces==b.mixedFaces && a.edgeOnlyCells==b.edgeOnlyCells;
}
static std::vector<C::Leaf> Plain(const C::Result& r)
{
    std::vector<C::Leaf> leaves;
    for(const auto& cell:r.cells) leaves.push_back({cell.origin,cell.lod});
    return leaves;
}

static std::array<unsigned,5> BruteContacts(const std::vector<C::Leaf>& sources)
{
    std::array<unsigned,5> problems{}; // overlap, >2:1 across faces, edges, corners, noncontacts.
    for(std::size_t i=0;i!=sources.size();++i) for(std::size_t j=0;j!=i;++j)
    {
        const auto& a=sources[i];const auto& b=sources[j];
        const auto ka=Keys(a.origin),kb=Keys(b.origin);
        const int da=1<<a.lod,db=1<<b.lod;
        unsigned touches=0;
        for(unsigned axis=0;axis!=3;++axis)
        {
            const auto m=(std::min)(ka[axis]+da,kb[axis]+db)-(std::max)(ka[axis],kb[axis]);
            if (m<0){ touches=4; break;}
            if (m==0) ++touches;
        }
        if (!touches || (touches<=3 && std::abs(static_cast<int>(a.lod)-static_cast<int>(b.lod))>1))
            ++problems[touches];
    }
    return problems;
}

static void CheckLeaves(const C::Request& r,const C::Result& result)
{
    CHECK(!result.cells.empty());
    const auto raw=Plain(result);
    CHECK((BruteContacts(raw)==std::array<unsigned,5>{}));
    std::int64_t volume=0;
    for(std::size_t i=0;i!=raw.size();++i)
    {
        const auto& leaf=raw[i];
        const auto& c=result.cells[i];
        if (i) CHECK(Keys(raw[i-1].origin)<Keys(leaf.origin));
        const int width=1<<leaf.lod;
        for(unsigned a=0;a!=3;++a)
        {
            const auto p=Keys(leaf.origin)[a];
            CHECK(p>=Keys(r.min)[a] && p+width<=Keys(r.max)[a] && (p-Keys(r.phase)[a])%width==0);
        }
        CHECK(Keys(c.phase)==Keys(r.phase));
        CHECK((T::RequiredSplitEdges(c.fineFaces)&c.splitEdges)==T::RequiredSplitEdges(c.fineFaces));
        volume+=width*width*width;
    }
    const auto lo=Keys(r.min),hi=Keys(r.max);
    CHECK(volume==(hi[0]-lo[0])*(hi[1]-lo[1])*(hi[2]-lo[2]));
}

static F Minus(F a,F b) {return {a.x-b.x,a.y-b.y,a.z-b.z};}
static F Plus(F a,F b) {return {a.x+b.x,a.y+b.y,a.z+b.z};}
static F Cross(F a,F b) {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static double Dot(F a,F b) {return a.x*b.x+a.y*b.y+a.z*b.z;}

static A::Result RealMesh(const C::Request& r,const C::Result& plan)
{
    constexpr double spacing=0.125;
    const A::Request grid{r.min,r.max,r.phase,{spacing},0.005};
    const F center{-0.097,0.020,0.026};
    const auto f=[&](U p){
        const double x=(p.x-spacing*r.phase.x)-center.x;
        const double y=(p.y-spacing*r.phase.y)-center.y;
        const double z=(p.z-spacing*r.phase.z)-center.z;
        return x*x+y*y+z*z-0.4142;
    };
    A::Result out;
    CHECK(A::Extract(grid,plan.cells.data(),plan.cells.size(),f,out)==A::Status::Ok);
    CHECK(out.tetrahedra==plan.stats.tetrahedra);
    CHECK(out.mesh.indices.size()%3==0 && !out.mesh.indices.empty());
    std::map<std::array<std::uint32_t,2>,std::array<unsigned,2>> edges;
    for(const auto& v:out.mesh.vertices)
    {
        CHECK(std::abs(Dot(v.normal,v.normal)-1.0)<1e-10);
        const auto radius=Minus(v.position,center);
        CHECK(Dot(radius,v.normal)>std::sqrt(Dot(radius,radius))*0.99999);
    }
    for(std::size_t i=0;i!=out.mesh.indices.size();i+=3)
    {
        F p[3]{};
        for(unsigned j=0;j!=3;++j)
        {
            const auto a=out.mesh.indices[i+j],b=out.mesh.indices[i+(j+1)%3];
            p[j]=Minus(out.mesh.vertices[a].position,center);
            CHECK(a!=b);
            if(a<b) ++edges[{a,b}][0]; else ++edges[{b,a}][1];
        }
        CHECK(Dot(Cross(Minus(p[1],p[0]),Minus(p[2],p[0])),Plus(Plus(p[0],p[1]),p[2]))>0);
    }
    for(const auto& edge:edges) CHECK((edge.second==std::array<unsigned,2>{1,1}));
    std::printf("Planner mesh: %zu leaves, %u balance splits, %u mixed faces, "
                "%u edge-only cells, %zu triangles, %zu paired mesh edges\n",
                plan.cells.size(),plan.stats.balanceSplits,plan.stats.mixedFaces,plan.stats.edgeOnlyCells,
                out.mesh.indices.size()/3,edges.size());
    return out;
}

static void PlansAndBudgets()
{
    constexpr C::Request r{{-8,-8,-8},{8,8,8},{},3,0};
    const C::Focus foci[]={{{1,1,1},{3,3,3},0},{{-5,-3,-4},{-3,-1,-1},1}};
    C::Result result,repeat;
    CHECK(C::Build(r,foci,2,result)==C::Status::Ok);
    CheckLeaves(r,result);
    CHECK(result.cells.size()>8 && result.stats.balanceSplits>0 && result.stats.mixedFaces>0 &&
          result.stats.edgeOnlyCells>0 && result.stats.requestedSplits>0);
    CHECK(C::Build(r,foci,2,repeat)==C::Status::Ok);
    CHECK(SameTopology(result,repeat) && SameStats(result.stats,repeat.stats));

    const C::Focus reversed[]={foci[1],foci[0]};
    CHECK(C::Build(r,reversed,2,repeat)==C::Status::Ok);
    CHECK(SameTopology(result,repeat) && SameStats(result.stats,repeat.stats));

    auto raw=Plain(result);
    std::reverse(raw.begin(),raw.end());
    CHECK(C::Decorate(r,raw.data(),raw.size(),repeat)==C::Status::Ok);
    CHECK(SameTopology(result,repeat) && repeat.stats.tetrahedra==result.stats.tetrahedra);
    CHECK(repeat.stats.refineCalls==0 && repeat.stats.balanceSplits==0);
    (void)RealMesh(r,result);

    const auto original=result;
    C::Limits limits;
    const auto rejected=[&](C::Status w){CHECK(w==C::Status::LimitExceeded);
        CHECK(SameTopology(original,result) && SameStats(original.stats,result.stats));};
    limits.maxLeaves=8;
    rejected(C::Build(r,foci,2,result,limits));
    limits={}; limits.maxRefineCalls=0;
    rejected(C::Build(r,foci,2,result,limits));
    limits={}; limits.maxCoverageVisits=1;
    rejected(C::Build(r,foci,2,result,limits));
    limits={}; limits.maxNeighborLookups=0;
    rejected(C::Build(r,foci,2,result,limits));
    limits={}; limits.maxFoci=1;
    rejected(C::Build(r,foci,2,result,limits));
    limits={}; limits.maxTetrahedra=original.stats.tetrahedra-1;
    rejected(C::Build(r,foci,2,result,limits));

    CHECK(C::Build(r,[](const C::Leaf&)->bool{throw std::runtime_error("test");},result)==C::Status::RefineFailed);
    CHECK(SameTopology(original,result) && SameStats(original.stats,result.stats));
    CHECK(C::Build(r,nullptr,1,result)==C::Status::InvalidRequest);
    auto badRaw=raw;
    badRaw.push_back(raw.front());
    CHECK(C::Decorate(r,badRaw.data(),badRaw.size(),result)==C::Status::InvalidCut);
    badRaw=raw;
    badRaw.erase(badRaw.begin());
    CHECK(C::Decorate(r,badRaw.data(),badRaw.size(),result)==C::Status::InvalidCut);
    badRaw=raw;
    badRaw.front().origin.x=8;
    CHECK(C::Decorate(r,badRaw.data(),badRaw.size(),result)==C::Status::InvalidCut);
    CHECK(SameTopology(original,result) && SameStats(original.stats,result.stats));

    const C::Focus updated{{-7,1,-6},{-2,5,-2},0};
    CHECK(C::Build(r,&updated,1,result)==C::Status::Ok);
    CHECK(!SameTopology(original,result));
    CHECK(C::Build(r,&updated,1,repeat)==C::Status::Ok);
    CHECK(SameTopology(result,repeat) && SameStats(result.stats,repeat.stats));
    CheckLeaves(r,result);
    (void)RealMesh(r,result);

    // A nonzero very large shared phase uses the same lookup algebra.
    constexpr std::int64_t phase=std::int64_t{1}<<25;
    const C::Request shifted{{phase-8,-phase-8,phase-8},{phase+8,-phase+8,phase+8},{phase,-phase,phase},3,0};
    const C::Focus focus{{phase+1,-phase+1,phase+1},{phase+3,-phase+3,phase+3},0};
    CHECK(C::Build(shifted,&focus,1,result)==C::Status::Ok);
    CheckLeaves(shifted,result);
    (void)RealMesh(shifted,result);

    const C::Focus outside{{31,31,31},{32,32,32},0};
    CHECK(C::Build(r,&outside,1,result)==C::Status::Ok);
    CHECK(result.cells.size()==8 && result.stats.tetrahedra==48 && result.stats.mixedFaces==0);
    const C::Focus touchingMax{{8,-1,-1},{9,1,1},0};
    CHECK(C::Build(r,&touchingMax,1,repeat)==C::Status::Ok);
    CHECK(SameTopology(result,repeat)); // Half-open boundary contact does not refine.
}

static void RejectEdgeOrCornerOnlyImbalance(bool corner)
{
    constexpr C::Request r{{0,0,0},{8,8,8},{},2,0};
    // Keep the low-corner root coarse. Split all the others to LOD1; then
    // further refine one child that only touches the coarse LOD2 root at a
    // corner (or edge). Ordinary face-only balancing would miss this.
    std::vector<C::Leaf> input{{{0,0,0},2}};
    const Key target{4,4,corner?4:0};
    for(std::int64_t x=0;x!=8;x+=2) for(std::int64_t y=0;y!=8;y+=2) for(std::int64_t z=0;z!=8;z+=2)
    {
        if(x<4 && y<4 && z<4) continue;
        if(Key{x,y,z}==target)
            for(int i=0;i!=2;++i) for(int j=0;j!=2;++j) for(int k=0;k!=2;++k)
                input.push_back({{x+i,y+j,z+k},0});
        else
            input.push_back({{x,y,z},1});
    }
    const auto bad=BruteContacts(input);
    CHECK(bad[0]==0 && bad[1]==0);
    if (corner)
        CHECK(bad[2]==0 && bad[3]>0);
    else
        CHECK(bad[2]>0);
    C::Result out;
    CHECK(C::Decorate(r,input.data(),input.size(),out)==C::Status::InvalidCut);
    CHECK(C::Build(r,[&](const C::Leaf& p){
        if (p.lod==2) return Keys(p.origin)!=Key{0,0,0};
        return p.lod==1 && Keys(p.origin)==target;
    },out)==C::Status::Ok);
    CheckLeaves(r,out);
    CHECK(out.stats.balanceSplits>0);
}

static void Bounds()
{
    constexpr auto bad= (std::numeric_limits<std::int64_t>::max)();
    C::Result result;
    CHECK(C::Build({{0,0,0},{8,16,24},{},3,0},nullptr,0,result)==C::Status::Ok);
    CHECK(result.cells.size()==6 && result.stats.tetrahedra==36);
    CHECK(C::Build({{0,0,0},{8,8,9},{},3,0},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{8,8,8},{},52,0},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{8,8,8},{bad,0,0},3,0},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{8,8,8},{},3,4},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{bad,8,8},{},3,0},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{8192,8,8},{},13,0},nullptr,0,result)==C::Status::InvalidRequest);
    CHECK(C::Build({{0,0,0},{8193,1,1},{},0,0},nullptr,0,result)==C::Status::LimitExceeded);
    CHECK(result.cells.size()==6 && result.stats.tetrahedra==36);

    constexpr auto span=std::int64_t{1}<<51;
    const C::Request large{{-span,-span,-span},{span,span,span},{},51,50};
    const C::Focus focus{{-span,-span,-span},{-span+5,-span+5,-span+5},50};
    CHECK(C::Build(large,&focus,1,result)==C::Status::Ok);
    CHECK(result.cells.size()==15 && result.stats.mixedFaces==3);
}

static void RepeatedFocusLayouts()
{
    constexpr C::Request r{{-11,-3,-1},{5,13,15},{-3,5,7},3,0};
    std::uint32_t sequence=0x13b75c9u;
    const auto next=[&](unsigned n){sequence=1664525u*sequence+1013904223u;return (sequence>>8u)%n;};
    C::Result actual,reordered;
    for (unsigned run=0;run!=24;++run)
    {
        std::array<C::Focus,3> goals{};
        for (auto& goal:goals)
        {
            const auto lo=Keys(r.min);
            goal.min={lo[0]+next(16),lo[1]+next(16),lo[2]+next(16)};
            goal.max={goal.min.x+1+next(4),goal.min.y+1+next(4),goal.min.z+1+next(4)};
            goal.targetLod=next(3);
        }
        CHECK(C::Build(r,goals.data(),goals.size(),actual)==C::Status::Ok);
        CheckLeaves(r,actual);
        std::reverse(goals.begin(),goals.end());
        CHECK(C::Build(r,goals.data(),goals.size(),reordered)==C::Status::Ok);
        CHECK(SameTopology(actual,reordered) && SameStats(actual.stats,reordered.stats));
        const A::Request grid{r.min,r.max,r.phase,{0.125},0.005};
        const auto sphere=[](U p){
            const double x=p.x+0.38,y=p.y-0.61,z=p.z-0.90;
            return x*x+y*y+z*z-0.41;
        };
        A::Result surface;
        CHECK(A::Extract(grid,actual.cells.data(),actual.cells.size(),sphere,surface)==A::Status::Ok);
        CHECK(!surface.mesh.indices.empty() && surface.tetrahedra==actual.stats.tetrahedra);
    }
}

int main()
{
    PlansAndBudgets();
    RepeatedFocusLayouts();
    RejectEdgeOrCornerOnlyImbalance(true);
    RejectEdgeOrCornerOnlyImbalance(false);
    Bounds();
    std::printf("planet_adaptive_cut: %u checks passed\n",checks);
}
