// Run: python3 -B tools/test_unified_field_cpu.py planet_adaptive_earth_window
#include "rendering/field/fieldmeshbridge.h"
#include "../source/rendering/field/planetadaptiveopen.h"
#include "../source/rendering/field/planetpreviewgeometry.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace O=UnifiedField::PlanetAdaptiveOpen;
namespace C=UnifiedField::PlanetAdaptiveCut;
namespace A=UnifiedField::PlanetAdaptiveSurface;
namespace G=UnifiedField::PlanetPreviewGeometry;
namespace PlanetTransition=UnifiedField::PlanetTransition;
using V=UnifiedField::Vec3;
using P=std::array<double,3>;
using Edge=std::array<P,2>;
using Windings=std::array<unsigned,2>;
using Edges=std::map<Edge,Windings>;

static unsigned checks=0;
static void Check(bool ok,int line)
{
    ++checks;
    if (!ok) {std::fprintf(stderr,"planet_adaptive_earth_window failed at line %d\n",line);std::exit(1);}
}
#define CHECK(x) Check((x),__LINE__)

static constexpr double Step=1024.0;
static constexpr std::size_t MaxDrawBytes=FieldMeshBridge::TriangleListByteBudget;
static constexpr std::size_t DrawBytesPerTri=3u*sizeof(Vertex);
static constexpr std::uint32_t SideTriLimit=MaxDrawBytes/DrawBytesPerTri/2u;
static constexpr std::uint32_t SideCallLimit=65536;

struct Fixture
{
    O::PairRequest request;
    O::Contract contract;
    std::vector<C::Leaf> low,high;
    unsigned up, across;
};

static double Earth(V p)
{
    const auto sample=G::EarthSurfaceWindow.SampleAt(p,[](V d,std::uint32_t seed) {
        return UnifiedField::PlanetField::Elevation{PlanetRelief::EarthLike(d,seed),0};
    });
    return sample.IsValid()? sample.value : std::numeric_limits<double>::quiet_NaN();
}

static Fixture Make(bool flip)
{
    Fixture f{};
    auto& r=f.request;
    // Plus Y uses X as the split coordinate; minus Z uses Y, exercising
    // opposite bottom side and a different transverse axis.
    f.up=flip?2u:1u;
    f.across=flip?0u:2u;
    r.axis=flip?1u:0u;
    r.bounds={flip?C::Index3{-12,-20,-6232}:C::Index3{-20,6212,-12},
              flip?C::Index3{12,20,-6212}:C::Index3{20,6232,12},{},1,0};
    r.anchor=flip?C::Index3{0,0,-6222}:C::Index3{0,6222,0};
    r.lattice={Step};
    r.cutRevision=9;
    r.fieldRevision=23;
    r.solidBottomFace=PlanetTransition::FaceBit(f.up,flip?1u:0u);

    C::Focus refine{r.bounds.min,r.bounds.max,0};
    C::Detail::SetAxis(refine.min,r.axis,0);
    C::Detail::SetAxis(refine.max,r.axis,8);
    C::Detail::SetAxis(refine.max,f.across,4);
    C::Result cut;
    CHECK(C::Build(r.bounds,&refine,1,cut)==C::Status::Ok);
    CHECK(cut.cells.size()==4640u && cut.stats.requestedSplits==320u);
    CHECK(cut.stats.mixedFaces>0 && cut.stats.tetrahedra<65536u);
    for (const auto& c:cut.cells)
        (C::Detail::Axis(c.origin,r.axis)<0 ? f.low:f.high).push_back({c.origin,c.lod});
    CHECK(f.low.size()==1200u && f.high.size()==3440u);
    CHECK(std::all_of(f.low.begin(),f.low.end(),[](auto c){return c.lod==1u;}));
    CHECK(std::any_of(f.high.begin(),f.high.end(),[](auto c){return c.lod==0u;}));
    CHECK(O::Prepare(r,f.low.data(),f.low.size(),f.high.data(),f.high.size(),f.contract)==O::Status::Ok);
    CHECK(f.contract.InterfaceTriangles()>2u*12u*10u);
    return f;
}

static P Point(FieldSurface::Vec3 v){return {v.x,v.y,v.z};}
static bool SameMesh(const A::Result& a,const A::Result& b)
{
    return a.origin.x==b.origin.x&&a.origin.y==b.origin.y&&a.origin.z==b.origin.z&&
        a.fieldCalls==b.fieldCalls&&a.latticeSamples==b.latticeSamples&&a.tetrahedra==b.tetrahedra&&
        a.mesh.indices==b.mesh.indices&&a.mesh.vertices.size()==b.mesh.vertices.size()&&
        std::equal(a.mesh.vertices.begin(),a.mesh.vertices.end(),b.mesh.vertices.begin(),[](const auto& v,const auto& w) {
            return Point(v.position)==Point(w.position)&&Point(v.normal)==Point(w.normal);
        });
}
static A::Limits Limits()
{
    A::Limits l;
    l.maxTriangles=SideTriLimit;
    l.maxFieldCalls=SideCallLimit;
    return l;
}

static bool ExteriorEdge(const Fixture& f,const Edge& e)
{
    const auto& r=f.request;
    for (unsigned a:{r.axis,f.across})
        for (auto i:{C::Detail::Axis(r.bounds.min,a),C::Detail::Axis(r.bounds.max,a)})
        {
            const double plane=(i-C::Detail::Axis(r.anchor,a))*Step;
            if (e[0][a]==plane&&e[1][a]==plane) return true;
        }
    return false;
}

static Edges Measure(const Fixture& f,const A::Result& m)
{
    CHECK(!m.mesh.vertices.empty() && m.mesh.indices.size()%3u==0u && !m.mesh.indices.empty());
    CHECK(m.fieldCalls<=SideCallLimit&&m.mesh.indices.size()/3u<=SideTriLimit);
    CHECK(m.latticeSamples>0&&m.tetrahedra>=m.latticeSamples);
    std::vector<Vertex> expanded;
    CHECK(FieldMeshBridge::Expand(m.mesh,expanded));
    CHECK(expanded.size()==m.mesh.indices.size()); // No float-collapsed triangles lost.
    V anchor{};
    CHECK(f.request.lattice.Position(f.request.anchor,anchor));
    CHECK(m.origin.x==anchor.x&&m.origin.y==anchor.y&&m.origin.z==anchor.z);
    for (const auto& v:m.mesh.vertices)
    {
        const V p{m.origin.x+v.position.x,m.origin.y+v.position.y,m.origin.z+v.position.z};
        const auto n=v.normal;
        CHECK(std::abs(n.x*n.x+n.y*n.y+n.z*n.z-1.0)<1e-12);
        CHECK(p.x*n.x+p.y*n.y+p.z*n.z>0.0);
        CHECK(std::abs(Earth(p))<100.0);
    }
    Edges edges;
    for (std::size_t i=0;i<m.mesh.indices.size();i+=3u)
        for (unsigned j=0;j!=3u;++j)
        {
            const auto a=Point(m.mesh.vertices.at(m.mesh.indices.at(i+j)).position);
            const auto b=Point(m.mesh.vertices.at(m.mesh.indices.at(i+(j+1u)%3u)).position);
            CHECK(a!=b);
            if (a<b) ++edges[{a,b}][0];
            else ++edges[{b,a}][1];
        }
    return edges;
}

static void Prove(const Fixture& f,const O::SideResult& low,const O::SideResult& high)
{
    std::array<Edges,2> local{Measure(f,low.surface),Measure(f,high.surface)};
    Edges united;
    std::map<P,std::vector<P>> perimeter;
    std::size_t seamEdges=0;
    unsigned refinedSeamEdges=0, regularSeamEdges=0;
    for (unsigned part=0;part!=2;++part)
    {
        std::size_t sideEdges=0;
        std::map<P,unsigned> seamDegree;
        for (const auto& [edge,d]:local[part])
        {
            if (d[0]+d[1]==1u)
            {
                const bool seam=edge[0][f.request.axis]==0.0&&edge[1][f.request.axis]==0.0;
                CHECK(seam!=ExteriorEdge(f,edge));
                if (seam)
                {
                    ++sideEdges;
                    if (part==0u)
                    {
                        if ((std::max)(edge[0][f.across],edge[1][f.across])<4.0*Step) ++refinedSeamEdges;
                        if ((std::min)(edge[0][f.across],edge[1][f.across])>6.0*Step) ++regularSeamEdges;
                    }
                    ++seamDegree[edge[0]];++seamDegree[edge[1]];
                    const auto other=local[1u-part].find(edge);
                    CHECK(other!=local[1u-part].end());
                    CHECK(d[0]==other->second[1]&&d[1]==other->second[0]);
                }
            }
            else CHECK((d==Windings{1,1}));
            united[edge][0]+=d[0]; united[edge][1]+=d[1];
        }
        auto terminals=0u;
        for (const auto& [p,n]:seamDegree)
        {
            CHECK(n==1u||n==2u);
            if (n==1u)
            {
                ++terminals;
                CHECK(ExteriorEdge(f,{p,p}));
            }
        }
        CHECK(terminals==2u && sideEdges>4u);
        CHECK(sideEdges==(part?high:low).interface.edges.size());
        if (!part) seamEdges=sideEdges;
    }
    const auto usesFineNode=[](const auto& support) {
        const auto odd=[](auto p){return p.x%2!=0||p.y%2!=0||p.z%2!=0;};
        return odd(support.a)||odd(support.b);
    };
    CHECK(refinedSeamEdges>0u&&regularSeamEdges>0u);
    CHECK(std::any_of(low.interface.edges.begin(),low.interface.edges.end(),[&](const auto& e){
        return usesFineNode(e.a)||usesFineNode(e.b);
    }));
    for (const auto& [edge,d]:united)
    {
        if (d[0]+d[1]==1u)
        {
            CHECK(ExteriorEdge(f,edge));
            perimeter[edge[0]].push_back(edge[1]); perimeter[edge[1]].push_back(edge[0]);
        }
        else CHECK((d==Windings{1,1}));
    }
    CHECK(!perimeter.empty());
    for (const auto& [p,next]:perimeter) { (void)p; CHECK(next.size()==2u); }
    auto p=perimeter.begin()->first, before=perimeter[p][0];
    std::set<P> walked;
    while (walked.insert(p).second)
    {
        const auto& n=perimeter.at(p);
        const auto next=n[0]==before?n[1]:n[0];
        before=p; p=next;
    }
    CHECK(p==perimeter.begin()->first && walked.size()==perimeter.size());
    const auto triangles=(low.surface.mesh.indices.size()+high.surface.mesh.indices.size())/3u;
    CHECK(triangles*DrawBytesPerTri<=MaxDrawBytes);
    std::printf("Earth window up-axis=%u: %zu seam edges (%u refined, %u regular interiors) / "
                "%zu exterior edges, %zu triangle-list bytes, %zu tris, %u real field evaluations\n",
                f.up,seamEdges,refinedSeamEdges,regularSeamEdges,perimeter.size(),triangles*DrawBytesPerTri,
                triangles,low.surface.fieldCalls+high.surface.fieldCalls);
}

static void Bake(bool flip)
{
    auto f=Make(flip);
    const auto& r=f.request;
    O::SideResult low,high;
    CHECK(O::ExtractSide(f.contract,O::Side::Low,r.fieldRevision,Earth,low,Limits())==O::Status::Ok);
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,Earth,high,Limits())==O::Status::Ok);
    CHECK(O::Validate(f.contract,low,high)==O::Status::Ok);
    Prove(f,low,high);

    O::PairResult accepted;
    CHECK(O::Accept(f.contract,std::move(low),std::move(high),accepted)==O::Status::Ok);
    CHECK(O::ExtractSide(f.contract,O::Side::Low,r.fieldRevision,Earth,low,Limits())==O::Status::Ok);
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,Earth,high,Limits())==O::Status::Ok);
    CHECK(SameMesh(low.surface,accepted.low)&&SameMesh(high.surface,accepted.high));
    if (flip) return;

    O::SideResult mismatched;
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,[](V p){return Earth(p)+1.0;},
                         mismatched,Limits())==O::Status::Ok);
    CHECK(O::Accept(f.contract,std::move(low),std::move(mismatched),accepted)==O::Status::InterfaceMismatch);
    CHECK(SameMesh(low.surface,accepted.low)&&SameMesh(high.surface,accepted.high));
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision+1,Earth,high,Limits())==O::Status::RevisionMismatch);
    CHECK(SameMesh(high.surface,accepted.high));

    auto tiny=Limits();
    tiny.maxFieldCalls=1;
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,Earth,high,tiny)==O::Status::LimitExceeded);
    CHECK(SameMesh(high.surface,accepted.high));
    tiny=Limits();
    tiny.maxTriangles=1;
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,Earth,high,tiny)==O::Status::LimitExceeded);
    CHECK(SameMesh(high.surface,accepted.high));
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,[](V){return 1.0;},high,Limits())==
          O::Status::SolidBoundaryNotInside);
    CHECK(SameMesh(high.surface,accepted.high));
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,[](V){return -1.0;},high,Limits())==
          O::Status::BoundaryNotOutside);
    CHECK(SameMesh(high.surface,accepted.high));
    CHECK(O::ExtractSide(f.contract,O::Side::High,r.fieldRevision,[](V p){return p.y-6222.0*Step;},
                         high,Limits())==O::Status::AmbiguousSeam);
    CHECK(SameMesh(high.surface,accepted.high));

    auto invalid=r;
    for (auto bad:{PlanetTransition::FaceBit(r.axis,0),
                  static_cast<std::uint8_t>(r.solidBottomFace|PlanetTransition::FaceBit(f.up,1)),
                  static_cast<std::uint8_t>(128)})
    {
        invalid.solidBottomFace=bad;
        CHECK(O::Prepare(invalid,f.low.data(),f.low.size(),f.high.data(),f.high.size(),f.contract)==O::Status::InvalidContract);
        CHECK(O::Validate(f.contract,low,high)==O::Status::Ok);
    }
    O::Contract airOnly;
    invalid.solidBottomFace=0;
    CHECK(O::Prepare(invalid,f.low.data(),f.low.size(),f.high.data(),f.high.size(),airOnly)==O::Status::Ok);
    CHECK(O::ExtractSide(airOnly,O::Side::High,r.fieldRevision,Earth,high,Limits())==O::Status::BoundaryNotOutside);
    CHECK(O::Validate(f.contract,low,high)==O::Status::Ok);
    CHECK(SameMesh(high.surface,accepted.high));
}
int main()
{
    Bake(false);
    Bake(true);
    std::printf("Planet adaptive Earth window: PASS (%u checks)\n",checks);
}
