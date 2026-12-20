#include "rendering/field/planetmultifaceearth.h"
#include <cstdio>
#include <cstdlib>
#include <map>
#include <set>

namespace M=UnifiedField::PlanetMultiFaceEarth;
using UnifiedField::Vec3;
static unsigned checks;
#define CHECK(c) do{++checks;if(!(c)){std::fprintf(stderr,"line %d: %s\n",__LINE__,#c);std::exit(1);}}while(false)
static void Closed(const M::Result& r)
{
    struct Edge{int count=0, orientation=0;};
    std::map<std::pair<unsigned,unsigned>,Edge> edges;
    const auto& m=r.mesh;
    CHECK(m.vertices.size()==r.vertexKeys.size());
    CHECK((std::set<UnifiedField::PlanetNestedEarth::VertexKey>(r.vertexKeys.begin(),r.vertexKeys.end()).size()==r.vertexKeys.size()));
    for(std::size_t i=0;i<m.indices.size();i+=3)
    {
        const unsigned a=m.indices[i],b=m.indices[i+1],c=m.indices[i+2];
        CHECK(a<m.vertices.size()&&b<m.vertices.size()&&c<m.vertices.size()&&a!=b&&b!=c&&a!=c);
        const auto p=m.vertices[a].position,q=m.vertices[b].position,s=m.vertices[c].position;
        using namespace FieldSurface::detail;
        CHECK(dot(cross({q.x-p.x,q.y-p.y,q.z-p.z},{s.x-p.x,s.y-p.y,s.z-p.z}),p)>0);
        const unsigned t[]{a,b,c,a};
        for(unsigned j=0;j<3;++j)
        {
            auto& use=edges[std::minmax(t[j],t[j+1])];
            ++use.count;use.orientation+=t[j]<t[j+1]?1:-1;
        }
    }
    for(auto [_,use]:edges) CHECK(use.count==2&&use.orientation==0);
    CHECK(m.vertices.size()+m.indices.size()/3==edges.size()+2);
    unsigned cursor=0;
    for(const auto f:r.faces){CHECK(f.firstIndex==cursor&&f.indexCount>0&&f.indexCount%3==0);cursor+=f.indexCount;}
    CHECK(cursor==m.indices.size());
}
int main()
{
    M::Result result{};
    for(auto d:{Vec3{1,0,-1},{-1,0,-1},{0,1,-1},{0,-1,-1},{1,1,1},{-1,-1,-1},{0,0,-1},
                   {.9999,0,-1},{1.0001,0,-1},{1,.99,-1},{1,1.01,-1}})
    {
        CHECK(M::Build(result,{8,6,d})==M::Status::Ok);
        CHECK(result.leavesPerLevel[6]>0);
        Closed(result);
    }
    const auto head=result.vertexKeys;
    CHECK(M::Build(result,{8,6,{0,0,0}})==M::Status::InvalidInput && head==result.vertexKeys);
    M::Request constrained{8,6,{1,1,1}};
    constrained.limits.maxTriangles=100;
    CHECK(M::Build(result,constrained)==M::Status::LimitExceeded && head==result.vertexKeys);
    CHECK(M::Build(result,{16,11,{1,.01,-1}})==M::Status::Ok);
    Closed(result);
    const auto extent=16<<11;
    unsigned seam=0,precise=0;
    for(auto k:result.vertexKeys)
        if(k[0]==extent&&k[2]==-extent) {++seam;precise+=(k[1]&3)==2;}
    CHECK(precise>3);
    std::printf("planet multiface Earth: %u checks; %zu high detail triangles, %u shared edge positions, %u finest\n",
        checks,result.mesh.indices.size()/3,seam,precise);
}
