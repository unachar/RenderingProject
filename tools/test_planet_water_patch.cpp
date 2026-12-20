// c++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Werror -pedantic
//   tools/test_planet_water_patch.cpp -o /tmp/test_planet_water_patch
#include "../source/rendering/field/planetwaterpatch.h"
#include "../source/rendering/field/planetpreviewgeometry.h"

#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <set>

namespace F=UnifiedField;
namespace P=F::PlanetField;
namespace C=F::PlanetPatchCohort;
namespace T=F::PlanetPatchStream;
namespace W=F::PlanetWaterPatch;
namespace G=F::PlanetPreviewGeometry;

namespace
{
    unsigned checks=0, matchingSeamVertices=0, matchingSeamEdges=0, checkedWet=0, checkedDry=0;
    double observedDepth=0.0, observedAbove=0.0;
    void Check(bool ok,int line,const char* expr)
    {
        ++checks;
        if(!ok) {std::fprintf(stderr,"planet water patch failure at %d: %s\n",line,expr); std::exit(1);}
    }
    #define CHECK(...) Check((__VA_ARGS__),__LINE__,#__VA_ARGS__)

    constexpr P::Planet Earth=G::EarthSurfaceWindow;
    constexpr C::Settings Settings{};
    template<class V> double Axis(V v,unsigned axis) {return axis==0?v.x:axis==1?v.y:v.z;}
    bool Same(F::Vec3 a,F::Vec3 b) {return a.x==b.x && a.y==b.y && a.z==b.z;}
    bool Same(P::Index3 a,P::Index3 b) {return a.x==b.x && a.y==b.y && a.z==b.z;}

    P::Elevation Relief(F::Vec3 u,std::uint32_t)
    {
        return {-500.0*std::tanh(400.0*u.z),11u}; // continuous fixed wet north / dry south
    }

    T::Batch Terrain(const P::Planet& planet,const C::Settings& settings,C::Key key)
    {
        T::Request request;
        CHECK(C::MakeRequest(planet,settings,key,request)==C::Status::Ok);
        T::Coordinator coordinator;
        const auto owner=coordinator.OpenOwner();
        CHECK(coordinator.Submit(owner,10,request)==T::SubmitStatus::Queued);
        auto work=coordinator.TakeWork();
        CHECK(work.has_value());
        auto completion=T::Bake(std::move(*work),Relief);
        CHECK(completion.Result()!=nullptr);
        return *completion.Result();
    }

    using Seam=std::set<std::array<double,6>>;
    Seam Face(const T::Patch& patch,F::Vec3 anchor,unsigned axis,double localFace)
    {
        Seam result;
        const auto& p=patch.result.origin;
        for(const auto& v:patch.result.mesh.vertices)
        {
            if(Axis(v.position,axis)==localFace)
                result.insert({(p.x-anchor.x)+v.position.x,(p.y-anchor.y)+v.position.y,
                               (p.z-anchor.z)+v.position.z,v.normal.x,v.normal.y,v.normal.z});
        }
        return result;
    }

    using Edge=std::array<std::array<double,3>,2>;
    std::multiset<Edge> FaceEdges(const T::Patch& patch,F::Vec3 anchor,unsigned axis,double localFace)
    {
        std::multiset<Edge> result;
        const auto p=patch.result.origin;
        const auto& mesh=patch.result.mesh;
        const auto project=[&](FieldSurface::Vec3 v) {
            return std::array<double,3>{(p.x-anchor.x)+v.x,(p.y-anchor.y)+v.y,(p.z-anchor.z)+v.z};
        };
        for(std::size_t i=0;i<mesh.indices.size();i+=3)
            for(unsigned j=0;j<3;++j)
            {
                const auto a=mesh.vertices[mesh.indices[i+j]].position;
                const auto b=mesh.vertices[mesh.indices[i+(j+1)%3]].position;
                if(Axis(a,axis)!=localFace || Axis(b,axis)!=localFace)
                    continue;
                const auto A=project(a);
                const auto B=project(b);
                result.insert(A<B?Edge{A,B}:Edge{B,A});
            }
        return result;
    }

    void Measure(const W::Pair& pair,double radius)
    {
        const auto allowance=1e-7;
        const double width=pair.cellSizeMetres*Settings.cellsPerAxis;
        std::size_t vertices=0, triangles=0;
        unsigned shared=0;
        for(unsigned n=0;n<C::TileCount;++n)
        {
            const auto& tile=pair.water[n];
            const auto& mesh=tile.result.mesh;
            vertices+=mesh.vertices.size();
            triangles+=mesh.indices.size()/3;
            const auto p=tile.result.origin;
            for(const auto& v:mesh.vertices)
            {
                CHECK(std::abs((p.x-pair.anchorMetres.x)+v.position.x)<=width &&
                      std::abs((p.y-pair.anchorMetres.y)+v.position.y)<=width &&
                      std::abs((p.z-pair.anchorMetres.z)+v.position.z)<=width);
                const F::Vec3 global{p.x+v.position.x,p.y+v.position.y,p.z+v.position.z};
                const double altitude=P::RadialAltitude(global,radius);
                CHECK(altitude<=allowance && altitude>=-(pair.chordErrorMetres+allowance));
                const double r=std::hypot(global.x,global.y,global.z);
                CHECK((v.normal.x*global.x+v.normal.y*global.y+v.normal.z*global.z)/r>0.9999999);
                observedDepth=(std::max)(observedDepth,-altitude);
                observedAbove=(std::max)(observedAbove,altitude);
            }
            for(std::size_t i=0;i<mesh.indices.size();i+=3)
            {
                const auto a=mesh.vertices[mesh.indices[i+0]].position;
                const auto b=mesh.vertices[mesh.indices[i+1]].position;
                const auto c=mesh.vertices[mesh.indices[i+2]].position;
                const F::Vec3 centre{p.x+(a.x+b.x+c.x)/3,p.y+(a.y+b.y+c.y)/3,p.z+(a.z+b.z+c.z)/3};
                const double altitude=P::RadialAltitude(centre,radius);
                CHECK(altitude<=allowance && altitude>=-(pair.chordErrorMetres+allowance));
                observedDepth=(std::max)(observedDepth,-altitude);
                observedAbove=(std::max)(observedAbove,altitude);
                if(std::abs(centre.z)>5000)
                {
                    const auto ground=Earth.SampleAt(centre,Relief);
                    CHECK(ground.IsValid());
                    if(centre.z>0) {CHECK(ground.value>120); ++checkedWet;}
                    else {CHECK(ground.value<-120); ++checkedDry;}
                }
            }
            for(unsigned axis=0;axis<3;++axis)
            {
                if(n&(1u<<axis)) continue;
                const auto& other=pair.water[n|(1u<<axis)];
                const auto a=Face(tile,pair.anchorMetres,axis,width);
                const auto b=Face(other,pair.anchorMetres,axis,0);
                CHECK(a==b);
                if(!a.empty()) ++shared;
                matchingSeamVertices+=static_cast<unsigned>(a.size());
                const auto edgesA=FaceEdges(tile,pair.anchorMetres,axis,width);
                const auto edgesB=FaceEdges(other,pair.anchorMetres,axis,0);
                CHECK(edgesA==edgesB);
                matchingSeamEdges+=static_cast<unsigned>(edgesA.size());
            }
        }
        CHECK(vertices==pair.vertices && triangles==pair.triangles);
        CHECK(vertices>0 && triangles>0 && shared>=3);
        CHECK(pair.preflight.fieldSamples>=pair.preflight.cornerSamples+vertices*6);
    }
}

int main()
{
    const auto nearY=C::Key{{0,194,0},0};
    auto terrain=Terrain(Earth,Settings,nearY);
    W::Pair out;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,{},out)==W::Status::Ok);
    CHECK(out.token==terrain.token && out.key==nearY);
    for(unsigned i=0;i<C::TileCount;++i)
        CHECK(Same(out.water[i].chunk,terrain.patches[i].chunk) &&
              Same(out.water[i].result.origin,terrain.patches[i].result.origin));
    CHECK(Same(out.anchorMetres,F::Vec3{0,194*32768.0,0}));
    CHECK(out.cellSizeMetres==2048 && out.chordErrorMetres>0.24 && out.chordErrorMetres<0.25);
    CHECK(out.preflight.candidatePatches==4 && out.preflight.cells==4*16*16*16 &&
          out.preflight.cornerSamples==4*17*17*17);
    F::PlanetFrame::RenderVec3 sceneAnchor;
    CHECK(G::MeshAnchorScene(out.anchorMetres,2.0,sceneAnchor));
    CHECK(sceneAnchor.x==0 && sceneAnchor.z==0 &&
          sceneAnchor.y==float((194.0*32768.0-Earth.radius)/G::MetresPerSceneUnit));
    const auto terrainTokens=out.token;
    const auto priorMesh=out.water[0].result.mesh.vertices.size();
    const auto priorCount=out.vertices;
    const auto preserve=[&](){CHECK(out.token==terrainTokens && out.vertices==priorCount &&
                                   out.water[0].result.mesh.vertices.size()==priorMesh);};
    Measure(out,Earth.radius);

    auto limits=W::Budget{};
    limits.maxCells=out.preflight.cells-1;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,limits,out)==W::Status::LimitExceeded);
    preserve();
    limits=W::Budget{};
    limits.maxSamples=out.preflight.fieldSamples-1;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,limits,out)==W::Status::LimitExceeded);
    preserve();
    limits=W::Budget{};
    limits.maxVertices=1;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,limits,out)==W::Status::LimitExceeded);
    preserve();
    limits=W::Budget{};
    limits.maxTriangles=1;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,limits,out)==W::Status::LimitExceeded);
    preserve();
    limits=W::Budget{};
    ++limits.maxTriangles;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,terrain,limits,out)==W::Status::LimitExceeded);
    preserve();
    CHECK(W::Build(Earth,Settings,nearY,{terrain.token.owner,terrain.token.revision+1},terrain,{},out)==W::Status::Stale);
    preserve();
    CHECK(W::Build(Earth,Settings,{{0,194,0},1},terrain.token,terrain,{},out)==W::Status::InvalidInput);
    preserve();
    CHECK(W::Build(Earth,Settings,{{(std::numeric_limits<std::int64_t>::max)(),0,0},0},
                   terrain.token,terrain,{},out)==W::Status::InvalidInput);
    preserve();
    auto malformed=terrain;
    std::swap(malformed.patches[0],malformed.patches[1]);
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
    preserve();
    malformed=terrain; malformed.patches[0].result.origin.y+=1;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
    preserve();
    malformed=terrain; malformed.patches[0].status=F::PlanetPatch::Status::LimitExceeded;
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
    preserve();
    malformed=terrain; malformed.patches.pop_back();
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
    preserve();
    const auto nonempty=std::find_if(terrain.patches.begin(),terrain.patches.end(),
        [](const auto& patch) {return !patch.result.mesh.vertices.empty();});
    CHECK(nonempty!=terrain.patches.end());
    const auto populated=static_cast<std::size_t>(nonempty-terrain.patches.begin());
    for(unsigned mutation=0;mutation<4;++mutation)
    {
        malformed=terrain;
        auto& mesh=malformed.patches[populated].result.mesh;
        if(mutation==0) mesh.indices.clear();
        if(mutation==1) mesh.vertices.clear();
        if(mutation==2) mesh.vertices[0].position.z=(std::numeric_limits<double>::quiet_NaN)();
        if(mutation==3) mesh.vertices[0].normal.x=(std::numeric_limits<double>::infinity)();
        CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
        preserve();
    }
    malformed=terrain; malformed.asteroid.emplace();
    CHECK(W::Build(Earth,Settings,nearY,terrain.token,malformed,{},out)==W::Status::MismatchedTerrain);
    preserve();

    // Compare two LODs, poles and the coordinate signs of a negative side.
    for(const auto key:{C::Key{{-194,0,0},0},C::Key{{0,0,49},2},C::Key{{0,-49,0},2}})
    {
        terrain=Terrain(Earth,Settings,key);
        CHECK(W::Build(Earth,Settings,key,terrain.token,terrain,{},out)==W::Status::Ok);
        CHECK(out.token==terrain.token && out.key==key);
        if(key.lod) CHECK(out.cellSizeMetres==8192 && out.chordErrorMetres>3.94 && out.chordErrorMetres<4.0);
        Measure(out,Earth.radius);
    }
    auto far=C::Key{{0,230,0},0};
    terrain=Terrain(Earth,Settings,far);
    CHECK(W::Build(Earth,Settings,far,terrain.token,terrain,{},out)==W::Status::Ok);
    CHECK(out.vertices==0 && out.triangles==0 && out.preflight.candidatePatches==0 &&
          out.preflight.cornerSamples==0 && out.preflight.fieldSamples==0 && out.token==terrain.token);
    CHECK(checkedWet>0 && checkedDry>0 && matchingSeamVertices>0 && matchingSeamEdges>0);
    std::printf("planet water patch: %u checks, %u exact seam vertices, %u exact seam edges, %u wet and %u dry triangle observations;"
                " max below/above datum %.9g / %.9g m\n",
                checks,matchingSeamVertices,matchingSeamEdges,checkedWet,checkedDry,observedDepth,observedAbove);
}
