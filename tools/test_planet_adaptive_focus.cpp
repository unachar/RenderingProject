// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Itools/field_mesh_bridge_cpu_test/stubs -Isource tools/test_planet_adaptive_focus.cpp -o /tmp/test_planet_adaptive_focus
#include "rendering/field/fieldmeshbridge.h"
#include "rendering/field/planetadaptivefocus.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <vector>

namespace P=UnifiedField::PlanetAdaptiveFocus;
namespace D=UnifiedField::PlanetAdaptiveDemo;
namespace A=UnifiedField::PlanetAdaptiveSurface;
using VertexKey=std::array<double,6>;
using FloatPoint=std::array<float,3>;
using Edge=std::array<FloatPoint,2>;
static unsigned checks=0;
static void Check(bool yes,int line)
{
    ++checks;
    if(!yes){std::fprintf(stderr,"planet_adaptive_focus: failed line %d\n",line);std::exit(EXIT_FAILURE);}
}
#define CHECK(x) Check((x),__LINE__)

static P::Key Select(UnifiedField::Vec3 eye,std::optional<P::Key> previous={})
{
    P::Key key;
    CHECK(P::Select({eye},previous,key)==P::Status::Ok);
    return key;
}
static P::Key Near(P::Sector value){return {P::Range::Near,value};}

static void CameraBins()
{
    const UnifiedField::Vec3 poses[]={{3,0,0},{-3,0,0},{0,3,0},{0,-3,0},{0,0,3},{0,0,-3}};
    for(unsigned i=0;i!=6;++i)
        CHECK(Select(poses[i])==Near(static_cast<P::Sector>(i)));

    const auto x=Near(P::Sector::PositiveX),y=Near(P::Sector::PositiveY);
    CHECK(Select({3.0,3.1,0},x)==x); // Stay within the angular Schmitt band.
    CHECK(Select({3.0,5.0,0},x)==y);
    CHECK(Select({4.9,5.0,0},y)==y);
    CHECK(Select({5.0,3.0,0},y)==x);
    CHECK(Select({0,0,0},y)==y);
    CHECK(Select({0,0,0})==Near(P::Sector::PositiveZ));

    const P::Key far{};
    CHECK(Select({40,0,0},x)==far && Select({0,0,-40},far)==far);
    CHECK(Select({8.3,0,0},far)==far && Select({8.3,0,0},x)==x);
    CHECK(Select({6,0,0},far)==x && Select({10.6,0,0},x)==far);
    CHECK(Select({3,0,0},x)==x);

    P::Key actual;
    P::View ortho{{500,0,0},{},true,4.0};
    CHECK(P::Select(ortho,{},actual)==P::Status::Ok && actual==x);
    ortho.orthographicHeight=12;
    CHECK(P::Select(ortho,x,actual)==P::Status::Ok && actual==far);
    ortho.orthographicHeight=0;
    CHECK(P::Select(ortho,x,actual)==P::Status::InvalidView && actual==far);
    const P::View bad{{(std::numeric_limits<double>::infinity)(),0,0}};
    CHECK(P::Select(bad,x,actual)==P::Status::InvalidView && actual==far);
    P::View noViewport{{3,0,0}};
    noViewport.lens.viewportHeightPixels=0;
    CHECK(P::Select(noViewport,{},actual)==P::Status::InvalidView&&actual==far);

    // In a stationary bin a renderer can compare just Key and avoid submitting
    // any new batch. Far-side orbit remains the same key in all directions.
    unsigned desiredChanges=0;
    auto last=far;
    const UnifiedField::Vec3 path[]={{40,0,0},{0,-40,0},{3,0,0},{3,0.2,0},{3,3.1,0},
                                    {3,5,0},{4.9,5,0},{0,40,0},{-40,0,0}};
    for(const auto& eye:path)
    {
        const auto current=Select(eye,last);
        if (current!=last) ++desiredChanges;
        last=current;
    }
    CHECK(desiredChanges==3);
}

static VertexKey Geometry(const FieldSurface::Vertex& v)
{
    return {v.position.x,v.position.y,v.position.z,v.normal.x,v.normal.y,v.normal.z};
}
using Triangle=std::array<VertexKey,3>;
static std::set<Triangle> GeometryKeys(const FieldSurface::Mesh& m)
{
    std::set<Triangle> keys;
    for(std::size_t i=0;i!=m.indices.size();i+=3)
    {
        Triangle triangle{Geometry(m.vertices[m.indices[i]]),Geometry(m.vertices[m.indices[i+1]]),
                          Geometry(m.vertices[m.indices[i+2]])};
        std::sort(triangle.begin(),triangle.end());
        CHECK(keys.insert(triangle).second);
    }
    return keys;
}
static FloatPoint XYZ(const Vertex& v){return {v.Pos.x,v.Pos.y,v.Pos.z};}

static void ValidateUpload(const P::Result& result)
{
    std::vector<Vertex> expanded;
    CHECK(FieldMeshBridge::Expand(result.surface.mesh,expanded));
    CHECK(expanded.size()==result.surface.mesh.indices.size());
    CHECK(expanded.size()*sizeof(Vertex)<=D::MaxExpandedBytes);
    std::map<Edge,std::array<unsigned,2>> welded;
    for(std::size_t i=0;i!=expanded.size();i+=3)
    {
        for(unsigned j=0;j!=3;++j)
        {
            const auto a=XYZ(expanded[i+j]),b=XYZ(expanded[i+(j+1)%3]);
            CHECK(a!=b);
            if(a<b) ++welded[{a,b}][0]; else ++welded[{b,a}][1];
        }
    }
    for(const auto& entry:welded) CHECK((entry.second==std::array<unsigned,2>{1,1}));
    const auto bytes=expanded.size()*sizeof(Vertex);
    std::printf("Asteroid focus: %u extra parents, %u leaves, %u tets, %zu tris, %zu B expanded VB\n",
                result.extraParents,result.leaves,result.plan.tetrahedra,expanded.size()/3u,bytes);
}

static void BakeBins()
{
    P::Result stable,full;
    A::Result previousStatic;
    CHECK(D::Build(previousStatic)==A::Status::Ok);
    CHECK(P::Bake({},stable)==P::Status::Ok);
    CHECK(stable.extraParents==0 && stable.authoredParents>0);
    ValidateUpload(stable);
    auto base=GeometryKeys(stable.surface.mesh);
    CHECK(base==GeometryKeys(previousStatic.mesh)); // Same static art, independent cut planning and ordering.

    for(unsigned i=0;i!=6;++i)
    {
        const auto key=Near(static_cast<P::Sector>(i));
        CHECK(P::Bake(key,full)==P::Status::Ok);
        ValidateUpload(full);
        CHECK(full.extraParents>0 && full.extraParents<=P::MaxExtraParents);
        CHECK(full.authoredParents==stable.authoredParents);
        CHECK(full.leaves==stable.leaves+7u*full.extraParents);
        CHECK(full.plan.balanceSplits==0); // Only LOD1 and LOD0; cannot be more than 2:1.
        CHECK(GeometryKeys(full.surface.mesh)!=base);
        if(i==0)
        {
            P::Result same;
            CHECK(P::Bake(key,same)==P::Status::Ok);
            CHECK(same.surface.mesh.indices==full.surface.mesh.indices);
            for(std::size_t j=0;j!=same.surface.mesh.vertices.size();++j)
                CHECK(Geometry(same.surface.mesh.vertices[j])==Geometry(full.surface.mesh.vertices[j]));
        }
    }

    const auto retained=GeometryKeys(full.surface.mesh);
    const auto retainedLeaves=full.leaves;
    const auto key=Near(P::Sector::PositiveZ);
    P::Limits limits;
    limits.planning.maxLeaves=4000;
    CHECK(P::Bake(key,full,limits)==P::Status::LimitExceeded);
    limits={};limits.extraction.maxTriangles=1;
    CHECK(P::Bake(key,full,limits)==P::Status::LimitExceeded);
    limits={};limits.extraction.maxFieldCalls=1;
    CHECK(P::Bake(key,full,limits)==P::Status::LimitExceeded);
    CHECK(P::Bake({P::Range::Far,P::Sector::PositiveX},full)==P::Status::InvalidFocus);
    CHECK(full.leaves==retainedLeaves&&GeometryKeys(full.surface.mesh)==retained);
    limits={};limits.extraParents=0;
    CHECK(P::Bake(key,full,limits)==P::Status::Ok && full.extraParents==0);
    CHECK(GeometryKeys(full.surface.mesh)==base);
}

int main()
{
    static_assert(sizeof(Vertex)==D::ExpandedVertexBytes);
    CameraBins();
    BakeBins();
    std::printf("planet_adaptive_focus: %u checks passed\n",checks);
}
