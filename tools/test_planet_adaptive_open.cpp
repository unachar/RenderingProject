// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic tools/test_planet_adaptive_open.cpp -o /tmp/test_planet_adaptive_open
#include "../source/rendering/field/planetadaptiveopen.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace O=UnifiedField::PlanetAdaptiveOpen;
namespace C=UnifiedField::PlanetAdaptiveCut;
namespace A=UnifiedField::PlanetAdaptiveSurface;
using V=UnifiedField::Vec3;
using Point=std::array<double,3>;
using Edge=std::array<Point,2>;
static unsigned checks=0;

static void Check(bool yes,int line)
{
    ++checks;
    if(!yes){std::fprintf(stderr,"planet_adaptive_open: failed line %d\n",line);std::exit(EXIT_FAILURE);}
}
#define CHECK(x) Check((x),__LINE__)

static constexpr C::Index3 phase{(std::int64_t{1}<<29)+17,-(std::int64_t{1}<<29)+9,5921};
static constexpr double step=0.125;
static constexpr V worldOrigin{step*phase.x,step*phase.y,step*phase.z};
static constexpr C::Index3 At(std::int64_t x,std::int64_t y,std::int64_t z)
{
    return {phase.x+x,phase.y+y,phase.z+z};
}
static V Local(V p) {return {p.x-worldOrigin.x,p.y-worldOrigin.y,p.z-worldOrigin.z};}
static double Sphere(V p)
{
    const auto v=Local(p);
    const double x=v.x-0.04,y=v.y+0.028,z=v.z-0.017;
    return x*x+y*y+z*z-0.3721;
}
static double ExactSphere(V p)
{
    const auto v=Local(p);
    return v.x*v.x+v.y*v.y+v.z*v.z-0.25;
}
static Point Key(FieldSurface::Vec3 p){return {p.x,p.y,p.z};}

static O::PairRequest Request()
{
    return {{At(-8,-8,-8),At(8,8,8),phase,2,1},0,phase.x,phase,{step},1.0/32.0,91,101};
}

struct Setup
{
    O::PairRequest request;
    O::Contract contract;
    std::vector<C::Leaf> low,high;
    C::Result whole;
};

static Setup Prepare()
{
    Setup f;
    f.request=Request();
    const C::Focus focus{At(0,-4,-4),At(1,4,4),1};
    CHECK(C::Build(f.request.bounds,&focus,1,f.whole)==C::Status::Ok);
    CHECK(f.whole.stats.mixedFaces>0);
    for(const auto& c:f.whole.cells)
        (c.origin.x<phase.x ? f.low : f.high).push_back({c.origin,c.lod});
    CHECK(!f.low.empty()&&!f.high.empty());
    CHECK(std::all_of(f.low.begin(),f.low.end(),[](const C::Leaf& c){return c.lod==2;}));
    CHECK(std::any_of(f.high.begin(),f.high.end(),[](const C::Leaf& c){return c.lod==1&&c.origin.x==phase.x;}));
    CHECK(O::Prepare(f.request,f.low.data(),f.low.size(),f.high.data(),f.high.size(),f.contract)==O::Status::Ok);
    CHECK(f.contract.InterfaceTriangles()>32);
    return f;
}

static std::size_t VerifyWeld(const A::Result& low,const A::Result& high,unsigned& lowOpen,unsigned& highOpen)
{
    std::map<Edge,std::array<unsigned,2>> both;
    const auto accumulate=[&](const A::Result& part,unsigned& open){
        std::map<Edge,std::array<unsigned,2>> local;
        CHECK(part.origin.x==worldOrigin.x && part.origin.y==worldOrigin.y && part.origin.z==worldOrigin.z);
        for(std::size_t i=0;i!=part.mesh.indices.size();i+=3)
            for(unsigned j=0;j!=3;++j)
            {
                const auto a=Key(part.mesh.vertices[part.mesh.indices[i+j]].position);
                const auto b=Key(part.mesh.vertices[part.mesh.indices[i+(j+1)%3]].position);
                CHECK(a!=b);
                const auto dir=a<b?0u:1u;
                const Edge key=a<b ? Edge{a,b} : Edge{b,a};
                ++local[key][dir];++both[key][dir];
            }
        open=0;
        for(const auto& e:local)
        {
            if (e.second[0]+e.second[1]==1u)
            {
                CHECK(e.first[0][0]==0.0&&e.first[1][0]==0.0);
                ++open;
            }
            else
            {
                CHECK((e.second==std::array<unsigned,2>{1,1}));
            }
        }
    };
    accumulate(low,lowOpen);
    accumulate(high,highOpen);
    CHECK(lowOpen==highOpen&&lowOpen>0);
    for(const auto& e:both) CHECK((e.second==std::array<unsigned,2>{1,1}));
    return both.size();
}

template<class Sample>
static void RealPair(const Setup& f,Sample sample,bool exact)
{
    O::SideResult low,high;
    CHECK(O::ExtractSide(f.contract,O::Side::Low,f.request.fieldRevision,sample,low)==O::Status::Ok);
    CHECK(O::ExtractSide(f.contract,O::Side::High,f.request.fieldRevision,sample,high)==O::Status::Ok);
    CHECK(!low.interface.edges.empty());
    CHECK(O::Validate(f.contract,low,high)==O::Status::Ok);
    const auto zeros=std::count_if(low.interface.nodes.begin(),low.interface.nodes.end(),[](const auto& n){return n.value==0.0;});
    CHECK(exact ? zeros>0 : zeros==0);

    unsigned l=0,r=0;
    const auto welded=VerifyWeld(low.surface,high.surface,l,r);
    CHECK(l==low.interface.edges.size()&&r==high.interface.edges.size());
    const auto vertices=low.interface.vertices.size();
    CHECK(vertices==l);
    const auto triangles=low.surface.mesh.indices.size()/3u+high.surface.mesh.indices.size()/3u;
    O::PairResult pair;
    CHECK(O::Accept(f.contract,std::move(low),std::move(high),pair)==O::Status::Ok);
    CHECK(pair.low.mesh.indices.size()/3u+pair.high.mesh.indices.size()/3u==triangles);
    CHECK(O::Accept(f.contract,std::move(low),std::move(high),pair)==O::Status::RevisionMismatch);
    CHECK(pair.low.mesh.indices.size()/3u+pair.high.mesh.indices.size()/3u==triangles);
    std::printf("Adaptive open pair%s: %zu interface triangles, %u open edges per side, %zu "
                "welded edges, %zu surface triangles, %zu exact-zero lattice nodes\n",
                exact?" (exact zero)":"",f.contract.InterfaceTriangles(),l,welded,triangles,
                static_cast<std::size_t>(zeros));
}

static void InvalidCases(const Setup& f)
{
    O::SideResult previous,low,high;
    const auto revision=f.request.fieldRevision;
    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision,Sphere,previous)==O::Status::Ok);
    const auto previousSize=previous.surface.mesh.indices.size(),oldEdges=previous.interface.edges.size();
    const auto prev=[&] {
        CHECK(previous.cutRevision==f.request.cutRevision&&previous.fieldRevision==revision);
        CHECK(previous.surface.mesh.indices.size()==previousSize&&previous.interface.edges.size()==oldEdges);
    };
    unsigned calls=0;
    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision+1,[&](V p){++calls;return Sphere(p);},previous)==O::Status::RevisionMismatch);
    CHECK(calls==0); prev();
    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision,[](V p){
        const auto q=Local(p);return (std::max)(std::abs(q.x),q.y*q.y+q.z*q.z-0.35);
    },previous)==O::Status::AmbiguousSeam); // More than one zero on a seam face.
    prev();
    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision,[](V p){
        const auto q=Local(p);return q.x*q.x+q.z*q.z-0.35;
    },previous)==O::Status::BoundaryNotOutside);
    prev();
    A::Limits limits;limits.maxFieldCalls=1;
    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision,Sphere,previous,limits)==O::Status::LimitExceeded);
    prev();

    CHECK(O::ExtractSide(f.contract,O::Side::Low,revision,Sphere,low)==O::Status::Ok);
    CHECK(O::ExtractSide(f.contract,O::Side::High,revision,[](V p){return 2*Sphere(p);},high)==O::Status::Ok);
    CHECK(low.interface.edges.size()==high.interface.edges.size());
    CHECK(O::Validate(f.contract,low,high)==O::Status::InterfaceMismatch); // Values differ even when roots agree.
    O::PairResult old;
    old.low.tetrahedra=762;old.high.tetrahedra=711;
    CHECK(O::Accept(f.contract,std::move(low),std::move(high),old)==O::Status::InterfaceMismatch);
    CHECK(old.low.tetrahedra==762&&old.high.tetrahedra==711);

    CHECK(O::ExtractSide(f.contract,O::Side::High,revision,[](V p){return Sphere(p)+0.09*Local(p).x;},high)==O::Status::Ok);
    CHECK(low.interface.nodes.size()==high.interface.nodes.size());
    CHECK(low.interface.nodes.front().value==high.interface.nodes.front().value);
    CHECK(O::Validate(f.contract,low,high)==O::Status::InterfaceMismatch); // Same seam densities, different derivatives.

    CHECK(O::ExtractSide(f.contract,O::Side::High,revision,Sphere,high)==O::Status::Ok);
    CHECK(O::Validate(f.contract,low,high)==O::Status::Ok);
    const auto validWinding=high.interface.edges[0].winding;
    high.interface.edges[0].winding=(std::numeric_limits<int>::min)();
    CHECK(O::Validate(f.contract,low,high)==O::Status::InterfaceMismatch);
    high.interface.edges[0].winding=-validWinding;
    CHECK(O::Validate(f.contract,low,high)==O::Status::InterfaceMismatch);
    high.interface.edges.erase(high.interface.edges.begin());
    CHECK(O::Validate(f.contract,low,high)==O::Status::InterfaceMismatch);

    auto bad=f.high;
    bad.front().origin.x=phase.x-1;
    auto copy=f.contract;
    CHECK(O::Prepare(f.request,f.low.data(),f.low.size(),bad.data(),bad.size(),copy)==O::Status::InvalidCut);
    CHECK(copy.InterfaceTriangles()==f.contract.InterfaceTriangles());
    bad=f.high;bad.pop_back();
    CHECK(O::Prepare(f.request,f.low.data(),f.low.size(),bad.data(),bad.size(),copy)==O::Status::InvalidCut);
    CHECK(copy.InterfaceTriangles()==f.contract.InterfaceTriangles());

    auto revised=f.request;
    ++revised.cutRevision;
    CHECK(O::Prepare(revised,f.low.data(),f.low.size(),f.high.data(),f.high.size(),copy)==O::Status::Ok);
    CHECK(O::ExtractSide(copy,O::Side::High,revision,Sphere,high)==O::Status::Ok);
    CHECK(O::Validate(f.contract,low,high)==O::Status::RevisionMismatch);
    CHECK(O::Accept(f.contract,std::move(low),std::move(high),old)==O::Status::RevisionMismatch);
    CHECK(old.low.tetrahedra==762&&old.high.tetrahedra==711);
}

static void DefaultClosed(const Setup& f)
{
    A::Result result;
    const A::Request all{f.request.bounds.min,f.request.bounds.max,phase,{step},1.0/32.0};
    CHECK(A::Extract(all,f.whole.cells.data(),f.whole.cells.size(),Sphere,result)==A::Status::Ok);
    const auto count=result.mesh.indices.size();
    C::Request closed=f.request.bounds;
    closed.max.x=phase.x;
    C::Result left;
    CHECK(C::Build(closed,nullptr,0,left)==C::Status::Ok);
    const A::Request half{closed.min,closed.max,phase,{step},1.0/32.0};
    CHECK(A::Extract(half,left.cells.data(),left.cells.size(),Sphere,result)==A::Status::BoundaryNotOutside);
    CHECK(result.mesh.indices.size()==count);
}

int main()
{
    const auto f=Prepare();
    RealPair(f,Sphere,false);
    RealPair(f,ExactSphere,true);
    InvalidCases(f);
    DefaultClosed(f);
    std::printf("planet_adaptive_open: %u checks passed\n",checks);
}
