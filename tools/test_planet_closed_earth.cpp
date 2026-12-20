// CPU only. Build with c++ -std=c++20 -O2 -Wall -Wextra -Werror -pedantic -Isource tools/test_planet_closed_earth.cpp.
#include "../source/rendering/field/planetclosedearth.h"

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

namespace P=UnifiedField::PlanetClosedEarth;
namespace G=UnifiedField::PlanetPreviewGeometry;
using V=FieldSurface::Vec3;
using Key=std::array<int,3>;
using Id=std::uint32_t;
using E=std::pair<Id,Id>;
static unsigned checks=0;
static void Check(bool ok,int line) {++checks; if(!ok){std::fprintf(stderr,"closed earth failed at %d\n",line);std::exit(1);}}
#define CHECK(x) Check(static_cast<bool>(x),__LINE__)
static std::array<double,3> XYZ(V p){return {p.x,p.y,p.z};}
static double Dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static double Radius(V p){return std::hypot(p.x,p.y,p.z);}
static V Sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V Cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static V F32(V p){return {static_cast<float>(p.x),static_cast<float>(p.y),static_cast<float>(p.z)};}
static Key KeyOf(V p,int n)
{
    const auto xyz=XYZ(p);
    double m=std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
    Key k{};
    for(int a=0;a<3;++a)
    {
        double t=xyz[a]*n/m;
        k[a]=static_cast<int>(std::round(t));
        CHECK(std::abs(t-k[a])<1e-9&&std::abs(k[a])<=n);
    }
    return k;
}
struct Use { Id from,to; unsigned face,triangle; };
using Samples=std::map<Key,FieldSurface::Vertex>;
static Samples Verify(unsigned n,P::Face fine,std::uint32_t seed)
{
    const auto fy=static_cast<unsigned>(fine);
    P::Request q;q.coarseCells=n;q.refinedFace=fine;q.seed=seed;
    P::Result result;
    CHECK(P::Build(result,q)==P::Status::Ok);
    const auto& mesh=result.mesh;
    std::size_t f=18*n*n+4*n, v=9*n*n+2*n+2;
    CHECK(mesh.indices.size()==3*f&&mesh.vertices.size()==v);
    CHECK(result.sceneCentre.x==G::CentreScene().x&&result.sceneCentre.y==G::CentreScene().y&&result.sceneCentre.z==G::CentreScene().z);
    Samples samples;
    std::vector<Key> keys;
    std::map<E,std::vector<Use>> edges;
    double minH=10000,maxH=-10000;
    for(const auto& vertex:mesh.vertices)
    {
        V pos=vertex.position;
        const auto k=KeyOf(pos,static_cast<int>(n));
        keys.push_back(k);
        CHECK(samples.emplace(k,vertex).second);
        UnifiedField::Vec3 direction{double(k[0]),double(k[1]),double(k[2])};
        double expected=PlanetRelief::EarthLike(direction,seed);
        double height=Radius(pos)*G::MetresPerSceneUnit-G::EarthSurfaceWindow.radius;
        CHECK(std::abs(expected-height)<1e-6);
        CHECK(std::abs(Radius(vertex.normal)-1)<1e-12&&Dot(vertex.normal,pos)>0);
        CHECK(std::abs(Radius(F32(pos))*G::MetresPerSceneUnit-Radius(pos)*G::MetresPerSceneUnit)<0.55);
        minH=std::min(minH,height); maxH=std::max(maxH,height);
    }
    CHECK(maxH-minH>100.0);
    unsigned next=0;
    long double solidAngle=0.0L;
    for(unsigned face=0;face!=6;++face)
    {
        const auto& range=result.faces[face];
        const bool refine=face==fy;
        const bool adjoining=face/2!=fy/2;
        unsigned cells=(refine?2u:1u)*n;
        CHECK(range.cellsPerSide==cells&&range.transitionCells==(adjoining?n:0u));
        CHECK(range.indexCount==(2u*cells*cells+range.transitionCells)*3&&range.firstIndex==next);
        next+=range.indexCount;
        for(unsigned it=range.firstIndex;it<next;it+=3)
        {
            Id a=mesh.indices[it],b=mesh.indices[it+1],c=mesh.indices[it+2];
            CHECK(a<v&&b<v&&c<v&&a!=b&&b!=c&&a!=c);
            for(auto id:{a,b,c}) CHECK(keys[id][face/2]==(face%2?-1:1)*static_cast<int>(n));
            const auto& ka=keys[a]; const auto& kb=keys[b]; const auto& kc=keys[c];
            const auto da=ka[0]*(kb[1]*kc[2]-kb[2]*kc[1])+ka[1]*(kb[2]*kc[0]-kb[0]*kc[2])+ka[2]*(kb[0]*kc[1]-kb[1]*kc[0]);
            // Exact integer angular determinant excludes a triangle with
            // three directions on the same great circle, even when unequal
            // elevations turn it into a nonzero-area physical triangle.
            CHECK(da>0);
            V x{double(ka[0]),double(ka[1]),double(ka[2])};
            V y{double(kb[0]),double(kb[1]),double(kb[2])};
            V z{double(kc[0]),double(kc[1]),double(kc[2])};
            solidAngle+=2*std::atan2(double(da),Radius(x)*Radius(y)*Radius(z)+Dot(x,y)*Radius(z)+Dot(y,z)*Radius(x)+Dot(z,x)*Radius(y));
            for(bool rounded:{false,true})
            {
                auto pos=[&](Id id){V p=mesh.vertices[id].position;return rounded? F32(p):p;};
                V x=pos(a),y=pos(b),z=pos(c);
                CHECK(Dot(Cross(Sub(y,x),Sub(z,x)),x)>0);
            }
            for(auto [s,t]:{E{a,b},E{b,c},E{c,a}})
                edges[std::minmax(s,t)].push_back({s,t,face,it/3});
        }
    }
    CHECK(next==mesh.indices.size());
    CHECK(std::abs(solidAngle-4*std::acos(-1.0L))<1.e-11L);
    CHECK(v+f==edges.size()+2);
    std::vector<std::vector<unsigned>> connected(f);
    unsigned fineSeam=0,coarseSeam=0;
    for(const auto& [edge,uses]:edges)
    {
        CHECK(uses.size()==2&&uses[0].from==uses[1].to&&uses[0].to==uses[1].from);
        auto a=uses[0],b=uses[1];
        connected[a.triangle].push_back(b.triangle);connected[b.triangle].push_back(a.triangle);
        if(a.face!=b.face)
        {
            bool coarse=a.face!=fy&&b.face!=fy;
            Key d=keys[edge.first]; for(unsigned j=0;j<3;++j) d[j]=std::abs(d[j]-keys[edge.second][j]);
            std::sort(d.begin(),d.end());
            CHECK(d[0]==0&&d[1]==0&&d[2]==(coarse?2:1));
            coarse?++coarseSeam:++fineSeam;
        }
    }
    CHECK(fineSeam==8*n&&coarseSeam==8*n);
    std::vector<bool> visited(f);
    std::vector<unsigned> queue{0};
    visited[0]=true;
    for(std::size_t i=0;i<queue.size();++i) for(auto t:connected[queue[i]])
        if(!visited[t]) {visited[t]=true;queue.push_back(t);}
    CHECK(queue.size()==f);
    if(n==P::MaxCoarseCells)
        std::printf("full cohort: %zu vertices, %zu triangles, %u exact 2:1 seam segments; sampled relief %.2f..%.2f m; expanded %zu bytes\n",v,f,fineSeam,minH,maxH,mesh.indices.size()*12u*sizeof(float));
    return samples;
}
int main()
{
    for(unsigned n:{1u,2u,3u,8u})
    {
        const auto ref=Verify(n,P::Face::NegativeZ,23);
        for(unsigned f=0;f!=6;++f)
        {
            auto map=Verify(n,static_cast<P::Face>(f),23);
            for(auto& [key,v]:ref)
                if(auto it=map.find(key); it!=map.end())
                    CHECK(XYZ(v.position)==XYZ(it->second.position)&&XYZ(v.normal)==XYZ(it->second.normal));
        }
    }
    Verify(P::MaxCoarseCells,P::Face::NegativeZ,23);
    Verify(8,P::Face::PositiveX,723);
    P::Result r;
    CHECK(P::Build(r)==P::Status::Ok);
    const auto before=r.mesh.vertices.data();const auto indices=r.mesh.indices;
    for(unsigned i=0;i!=7;++i)
    {
        P::Request q;
        if(i==0)q.coarseCells=0;
        if(i==1)q.coarseCells=P::MaxCoarseCells+1;
        if(i==2)q.refinedFace=static_cast<P::Face>(7);
        if(i==3)q.limits.maxVertices=static_cast<Id>(r.mesh.vertices.size()-1);
        if(i==4)q.limits.maxTriangles=static_cast<Id>(r.mesh.indices.size()/3-1);
        if(i==5)q.limits.maxExpandedBytes=r.mesh.indices.size()*48u-1;
        if(i==6)q.limits.maxReliefSamples=5u*static_cast<Id>(r.mesh.vertices.size())-1;
        CHECK(P::Build(r,q)==(i<3?P::Status::InvalidInput:P::Status::LimitExceeded));
        CHECK(r.mesh.vertices.data()==before&&r.mesh.indices==indices);
    }
    std::printf("closed Earth mixed surface: %u checks passed. No renderer run.\n",checks);
}
