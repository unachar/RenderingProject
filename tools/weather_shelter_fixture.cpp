#include "../source/science/meteorology/rainshelter.h"
#include "../source/rendering/meshlets/meshletbuilder.h"
#include <cassert>
#include <vector>
#include <array>
#include <cstdio>
using namespace WeatherShelter;
int main()
{
    const auto quad = [](const Probe& p, double x0, double x1, double y, double z0, double z1) {
        return TriMask(p, {x0,y,z0}, {x0,y,z1}, {x1,y,z0}) |
               TriMask(p, {x1,y,z1}, {x0,y,z1}, {x1,y,z0});
    };
    auto p = MakeProbe({0,0,0}, 1,0,0);
    assert(Exposure(0)==1 && Exposure(31)==0);
    assert(quad(p,-4,4,3,-4,4)==31);
    assert(quad(p,-4,4,-3,-4,4)==0 && quad(p,-4,4,300,-4,4)==0);
    assert(TriMask(p,{4,-5,-2},{4,6,-2},{4,6,3})==0);
    assert(TriMask(p,{-4,4,0},{-4,4,0},{5,4,0})==0);
    assert(Exposure(quad(p,0,4,4,-4,4))>0 && Exposure(quad(p,0,4,4,-4,4))<1);
    assert((quad(p,-3,-1,3,-3,3)|quad(p,1,3,3,-3,3))==0);
    assert(quad(MakeProbe({0,0,0}, 1,8,0),-5,-1,4,-2,2)==31);
    assert(quad(MakeProbe({0,0,0}, .01,0,0),-400,400,300,-400,400)==31);
    assert(IntersectsSphere(p,{0,4,0},2) && !IntersectsSphere(p,{15,4,0},2));
    // Use the engine's real meshlet builder, with a deliberately open skylight and disconnected tiles.
    struct Vertex { struct {float x,y,z;} Position; };
    struct Mesh { std::vector<Vertex> CpuVertices; std::vector<unsigned> CpuIndices; std::array<Meshlets::Asset,1> MeshletLODs; };
    Mesh flat; std::vector<Meshlets::Position> positions;
    for(int z=-12;z<12;++z) for(int x=-12;x<12;++x)
    {
        if(x>=-2&&x<2&&z>=-2&&z<2) continue;
        unsigned start=unsigned(positions.size());
        for(auto d : std::array<std::array<int,2>,4>{{{0,0},{1,0},{0,1},{1,1}}})
        {
            const float px=float(x+d[0]),pz=float(z+d[1]),py=4+.125f*px;
            positions.push_back({px,py,pz}); flat.CpuVertices.push_back({{px,py,pz}});
        }
        for(unsigned i: {0u,1u,2u,1u,3u,2u}) flat.CpuIndices.push_back(start+i);
    }
    Mesh accelerated=flat;
    accelerated.MeshletLODs[0]=Meshlets::Build(positions,flat.CpuIndices,{32,24,4});
    size_t tested=0,testedFlat=0,rays=0;
    for(int z=-13;z<=13;++z) for(int x=-13;x<=13;++x) for(double wind: {-3.,0.,5.})
    {
        const auto probe=MakeProbe({x+.21,.13,z+.33},1.,wind,-.5);
        WorkBudget a,b;
        const auto result=MeshMask(accelerated,probe,0,a);
        assert(result==MeshMask(flat,probe,0,b));
        tested+=32768-a.triangles; testedFlat+=32768-b.triangles; rays+=5;
    }
    assert(tested<testedFlat/4);
    WorkBudget a,b,c,d,e{0,0}; assert(MeshMask(accelerated,p,0,a)==0); // hole in the middle of the bounding box
    assert(MeshMask(accelerated,MakeProbe({4,0,0},1.,0.,0.),0,b)==31);
    assert(MeshMask(accelerated,MakeProbe({4,9,0},1.,0.,0.),0,c)==0);
    assert(MeshMask(flat,MakeProbe({4,0,0},1.,0.,0.),2,e)==2);
    assert(MeshMask(accelerated,MakeProbe({4,0,0},1.,0.,0.),2,e)==2);
    Mesh list; for(auto idx:flat.CpuIndices) list.CpuVertices.push_back(flat.CpuVertices[idx]);
    assert(MeshMask(list,MakeProbe({4,0,0},1.,0.,0.),0,d)==31); // non-indexed engine primitive
    auto insideBox=p; for(auto& o:insideBox.origin) o.y-=4;
    assert(BoxMask(insideBox,{3,.1,3},0)==31);
    for(auto& o:insideBox.origin) o.x-=6;
    assert(BoxMask(insideBox,{3,.1,3},0)==0);
    std::printf("%zu batched rays, matching exact meshlet vs indexed geometry; %zu/%zu triangles examined\n", rays,tested,testedFlat);
    State s; int count=0;
    auto q=[&](const Probe& r){ ++count; return quad(r,-4,4,3,-4,4); };
    assert(UpdateWith(s,.016, {0,0,0},1,0,0,3,q)==0);
    for(int i=0;i<120;i++) UpdateWith(s,1./120., {0,0,0},1,0,0,3,q);
    assert(count>=7 && count<=10);
    assert(UpdateWith(s,.016, {25,0,0},1,0,0,3,q)==1);
    assert(UpdateWith(s,.016, {0,0,0},1,0,0,4,q)==0);
    assert(UpdateWith(s,.016, {0,0,0},1,0,0,5,[](const Probe&){return 0u;})==1);
    // A moving awning reaches a stationary camera: once sampled, no near streak remains.
    assert(UpdateWith(s,.126, {0,0,0},1,0,0,5,q)==0);
    // Once the roof is gone streaks fade back rather than popping on.
    const float release=UpdateWith(s,.126,{0,0,0},1,0,0,5,[](const Probe&){return 0u;});
    assert(release>0.f && release<1.f);
    assert(UpdateWith(s,.016, {0,0,0},0,0,0,5,q)==1);
    assert(UpdateWith(s,.016, {NAN,0,0},1,0,0,5,q)==1);
    State flight;
    int passes=0;
    for(int i=0;i<120;++i) UpdateWith(flight,1./120.,{i*8.,0,0},1,0,0,7,[&](const Probe&){++passes;return 0u;});
    assert(passes<=10); // repeated long camera jumps must not trigger an ECS sweep every frame
    std::puts("roof, open sky, walls, cavity, partial overhang, wind drift, units, cache/cut/epoch PASS");
}
