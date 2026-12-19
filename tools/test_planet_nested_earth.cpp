// Portable nested Earth bake contract; no renderer needed.
#include "../source/rendering/field/planetnestedearth.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace N=UnifiedField::PlanetNestedEarth;
namespace G=UnifiedField::PlanetPreviewGeometry;
using V=FieldSurface::Vec3;
using K=std::array<long long,3>;
using Id=std::uint32_t;
using Edge=std::pair<Id,Id>;
static unsigned checks=0;
static void Check(bool b,int line){++checks;if(!b){std::fprintf(stderr,"nested Earth failed line %d\n",line);std::exit(1);}}
#define CHECK(x) Check(static_cast<bool>(x),__LINE__)
static double Len(V p){return std::hypot(p.x,p.y,p.z);}
static double Dot(V a,V b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static V Sub(V a,V b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static V Cross(V a,V b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static V Unit(V a){const auto d=Len(a);return {a.x/d,a.y/d,a.z/d};}
static V F32(V a){return {static_cast<float>(a.x),static_cast<float>(a.y),static_cast<float>(a.z)};}
static K RecoverKey(V a,int extent)
{
    const auto scale=extent/std::max({std::abs(a.x),std::abs(a.y),std::abs(a.z)});
    K k{};unsigned i=0;
    for(auto c:{a.x,a.y,a.z}){const auto q=scale*c;k[i]=std::llround(q);CHECK(std::abs(q-k[i])<1.e-8);++i;}
    return k;
}
static long long Det(K a,K b,K c)
{
    return a[0]*(b[1]*c[2]-b[2]*c[1])+a[1]*(b[2]*c[0]-b[0]*c[2])+a[2]*(b[0]*c[1]-b[1]*c[0]);
}
static K ProjectKey(unsigned face,int e,int u,int v)
{
    switch(face)
    {
    case 0:return {e,u,v};case 1:return {-e,-u,v};
    case 2:return {v,e,u};case 3:return {v,-e,-u};
    case 4:return {u,v,e};default:return {-u,v,-e};
    }
}
struct Use{Id triangle,from,to;};
static N::Result Verify(unsigned n,unsigned depth,unsigned focus,unsigned seed)
{
    const int extent=static_cast<int>(n<<depth);
    N::Request q;q.coarseCells=n;q.levels=depth;q.focusFace=static_cast<N::Face>(focus);q.seed=seed;
    N::Result r;
    CHECK(N::Build(r,q)==N::Status::Ok);
    const auto& m=r.mesh;const auto f=12*n*n+112*depth,v=f/2+2;
    CHECK(m.vertices.size()==v&&m.indices.size()==3*f);
    CHECK(r.sceneCentre.x==G::CentreScene().x&&r.sceneCentre.y==G::CentreScene().y&&r.sceneCentre.z==G::CentreScene().z);
    for(unsigned l=0;l<r.leavesPerLevel.size();++l)
    {
        const unsigned leaves=l==0?6*n*n-(depth?16:0):l>depth?0:l==depth?64:48;
        CHECK(r.leavesPerLevel[l]==leaves);
    }
    std::vector<K> key;std::map<K,Id> unique;
    for(const auto& vertex:m.vertices)
    {
        const auto p=vertex.position,kpos=Unit(p);const K k=RecoverKey(p,extent);
        CHECK(unique.emplace(k,static_cast<Id>(key.size())).second);key.push_back(k);
        CHECK(std::abs(Len(p)*G::MetresPerSceneUnit-G::EarthSurfaceWindow.radius-PlanetRelief::EarthLike({kpos.x,kpos.y,kpos.z},seed))<2.e-5);
        CHECK(std::abs(Len(vertex.normal)-1)<1.e-12&&Dot(vertex.normal,p)>0);
    }
    std::map<Edge,std::vector<Use>> adjacent;
    std::vector<std::vector<Id>> neighbors(f);
    long double solid=0;unsigned first=0;
    for(unsigned face=0;face<6;++face)
    {
        const auto range=r.faces[face];
        CHECK(range.firstIndex==first&&range.indexCount==3*(2*n*n+(face==focus?112*depth:0)));
        first+=range.indexCount;
        for(unsigned i=range.firstIndex;i<first;i+=3)
        {
            std::array<Id,3> ids{m.indices[i],m.indices[i+1],m.indices[i+2]};
            for(auto j:ids)CHECK(j<v&&key[j][face/2]==(face%2?-extent:extent));
            const auto a=m.vertices[ids[0]].position,b=m.vertices[ids[1]].position,c=m.vertices[ids[2]].position;
            CHECK(Det(key[ids[0]],key[ids[1]],key[ids[2]])>0);
            CHECK(Dot(Cross(Sub(F32(b),F32(a)),Sub(F32(c),F32(a))),F32(a))>0);
            const auto x=Unit(a),y=Unit(b),z=Unit(c);
            solid+=2*std::atan2(Dot(x,Cross(Sub(y,x),Sub(z,x))),1+Dot(x,y)+Dot(y,z)+Dot(z,x));
            for(unsigned j=0;j<3;++j){auto s=ids[j],t=ids[(j+1)%3];adjacent[std::minmax(s,t)].push_back({i/3,s,t});}
        }
    }
    CHECK(first==3*f&&std::abs(solid-4*std::acos(-1.0L))<1.e-9L);
    CHECK(v+f==adjacent.size()+2);
    for(auto& kv:adjacent)
    {
        const auto& es=kv.second;CHECK(es.size()==2&&es[0].from==es[1].to&&es[0].to==es[1].from);
        neighbors[es[0].triangle].push_back(es[1].triangle);neighbors[es[1].triangle].push_back(es[0].triangle);
    }
    // Every one of the 4x8 segments around *each* finer island must have
    // the same two actual vertex IDs in the coarse neighbour and fine leaf.
    // A coarse whole edge/chord or duplicate midway samples would fail.
    for(unsigned l=0;l<depth;++l)
    {
        const int parentStep=2<<(depth-l), radius=2*parentStep;
        const auto index=[&](int u,int v){return unique.at(ProjectKey(focus,extent,u,v));};
        const auto seam=[&](Id a,Id m,Id b)
        {
            CHECK(adjacent.count(std::minmax(a,b))==0);
            for(auto e:{Edge{a,m},Edge{m,b}})
            {
                const auto& use=adjacent.at(std::minmax(e.first,e.second));
                CHECK(use.size()==2);
                // Canonical cube-lattice determinant measures projected 2x
                // triangle area times face extent. Across each seam, the
                // coarse fan triangle is twice the fine triangle's area.
                auto area=[&](Id faceId)
                {
                    const auto* k=r.mesh.indices.data()+3*faceId;
                    return Det(key[k[0]],key[k[1]],key[k[2]]);
                };
                const auto x=area(use[0].triangle),y=area(use[1].triangle);
                CHECK(2*std::min(x,y)==std::max(x,y));
            }
        };
        for(int t=-radius;t<radius;t+=parentStep)for(int sign:{-1,1})
        {
            seam(index(t,sign*radius),index(t+parentStep/2,sign*radius),index(t+parentStep,sign*radius));
            seam(index(sign*radius,t),index(sign*radius,t+parentStep/2),index(sign*radius,t+parentStep));
        }
    }
    std::vector<bool> seen(f,false);std::vector<Id> queue{0};seen[0]=true;
    for(std::size_t i=0;i<queue.size();++i)for(auto j:neighbors[queue[i]])if(!seen[j]){seen[j]=true;queue.push_back(j);}
    CHECK(queue.size()==f);
    return r;
}
// Measured radial ray intersections, not just vertex samples. Centred test
// rays deliberately avoid grid diagonals and edges; using all face triangles
// also independently rejects holes or overlapping angular coverage.
static double Measure(const N::Result& r,V ray,bool packed=false)
{
    const auto& mesh=r.mesh;const auto range=r.faces[5];int hits=0;double radius=0;
    for(unsigned i=range.firstIndex;i<range.firstIndex+range.indexCount;i+=3)
    {
        auto a=mesh.vertices[mesh.indices[i]].position,b=mesh.vertices[mesh.indices[i+1]].position,c=mesh.vertices[mesh.indices[i+2]].position;
        if(packed){a=F32(a);b=F32(b);c=F32(c);}
        auto e1=Sub(b,a),e2=Sub(c,a);auto p=Cross(ray,e2);
        double det=Dot(e1,p);if(std::abs(det)<1.e-13)continue;
        auto tvec=Sub({},a);const double u=Dot(tvec,p)/det;if(u<0||u>1)continue;
        auto q=Cross(tvec,e1);double v=Dot(ray,q)/det;if(v<0||u+v>1)continue;
        const double t=Dot(e2,q)/det;if(t<=0)continue;
        ++hits;radius=t*G::MetresPerSceneUnit;
    }
    CHECK(hits==1);
    return radius;
}
int main()
{
    for(unsigned f=0;f<6;++f){Verify(8,1,f,23);Verify(10,3,f,877);}
    const auto coarse=Verify(16,0,5,23), fine=Verify(16,10,5,23);
    Verify(N::MaxCoarseCells,N::MaxLevels,2,33);
    double rms0=0,rms1=0,worst0=0,worst1=0,worstPacked=0,rmsPacked=0;
    for(int y=-8;y<8;++y)for(int x=-8;x<8;++x)
    {
        V d=Unit({(x+.273)*5.e-5,(y+.637)*5.e-5,-1});
        const auto truth=G::EarthSurfaceWindow.radius+PlanetRelief::EarthLike({d.x,d.y,d.z},23);
        const double a=std::abs(Measure(coarse,d)-truth),b=std::abs(Measure(fine,d)-truth);
        const auto packed=std::abs(Measure(fine,d,true)-truth);worstPacked=std::max(worstPacked,packed);rmsPacked+=packed*packed;
        rms0+=a*a;rms1+=b*b;worst0=std::max(a,worst0);worst1=std::max(b,worst1);
    }
    rms0=std::sqrt(rms0/256);rms1=std::sqrt(rms1/256);
    std::printf("N16 L0 vs L10, 256 fixed ROI radial probes: rms %.6f -> %.6f m, max %.6f -> %.6f m\n",rms0,rms1,worst0,worst1);
    std::printf("N16 L10 same ROI, centre-relative positions rounded to binary32 (no render): rms %.6f m, max %.6f m\n",std::sqrt(rmsPacked/256),worstPacked);
    CHECK(rms1<rms0*.10&&worst1<worst0*.25&&worstPacked<1.);
    // Cover a whole focus face, including outer/coarse/transition/inner
    // regions. One and only one intersection is required on each ray.
    for(int y=-16;y<16;++y)for(int x=-16;x<16;++x)
        CHECK(Measure(fine,Unit({(x+.173)/16.,(y+.681)/16.,-1}))>0.);
    // In the outer region changing D must not change raw geometry/normals.
    for(unsigned face=0;face<5;++face)
        for(unsigned i=0;i<coarse.faces[face].indexCount;++i)
        {
            auto get=[&](const N::Result& r){return r.mesh.vertices[r.mesh.indices[r.faces[face].firstIndex+i]];};
            auto a=get(coarse),b=get(fine);CHECK(Len(Sub(a.position,b.position))==0&&Len(Sub(a.normal,b.normal))==0);
        }
    N::Result old;N::Request q;CHECK(N::Build(old,q)==N::Status::Ok);const auto* ptr=old.mesh.vertices.data();
    for(unsigned k=0;k<8;++k)
    {
        N::Request bad;
        if(k==0)bad.coarseCells=7;
        if(k==1)bad.coarseCells=9;
        if(k==2)bad.levels=N::MaxLevels+1;
        if(k==3)bad.focusFace=static_cast<N::Face>(6);
        if(k==4)bad.limits.maxVertices=static_cast<Id>(old.mesh.vertices.size()-1);
        if(k==5)bad.limits.maxReliefSamples=static_cast<Id>(5*old.mesh.vertices.size()-1);
        if(k==6)bad.limits.maxExpandedBytes=old.mesh.indices.size()*48-1;
        if(k==7)bad.limits.maxTriangles=static_cast<Id>(old.mesh.indices.size()/3-1);
        CHECK(N::Build(old,bad)==(k<4?N::Status::InvalidInput:N::Status::LimitExceeded));
        CHECK(old.mesh.vertices.data()==ptr);
    }
    std::printf("nested Earth: %u checks passed (CPU).\n",checks);
}
