// Portable contract for a snapped within-face Earth ROI. No graphics runtime.
#include "../source/rendering/field/planetnestedearth.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>
#include <vector>

namespace N=UnifiedField::PlanetNestedEarth;
using K=std::array<int,3>;
using Edge=std::pair<unsigned,unsigned>;
static unsigned checks=0;
static void Test(bool ok,int line){++checks;if(!ok){std::fprintf(stderr,"moving focus failed line %d\n",line);std::exit(1);}}
#define CHECK(x) Test(bool(x),__LINE__)
static K Recover(FieldSurface::Vec3 p,int extent)
{
    const double mult=extent/std::max({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
    K v{};unsigned i=0;
    for(double x:{p.x,p.y,p.z}){v[i]=static_cast<int>(std::llround(mult*x));CHECK(std::abs(v[i]-mult*x)<1.e-8);++i;}
    return v;
}
static K Cube(unsigned f,int e,int u,int v)
{
    switch(f){case 0:return {e,u,v};case 1:return {-e,-u,v};case 2:return {v,e,u};
    case 3:return {v,-e,-u};case 4:return {u,v,e};default:return {-u,v,-e};}
}
static void Verify(unsigned n,unsigned l,unsigned f,int u,int v,unsigned seed)
{
    const int extent=static_cast<int>(n<<l);
    N::Request q;q.coarseCells=n;q.levels=l;q.seed=seed;q.focusFace=static_cast<N::Face>(f);
    N::Focus k{};
    const auto dir=Cube(f,extent,u,v);
    CHECK(N::SnapDirection(q,{static_cast<double>(dir[0]),static_cast<double>(dir[1]),static_cast<double>(dir[2])},k));
    N::Focus k2{};CHECK(N::SnapFocus(q,double(u)/extent,double(v)/extent,k2));CHECK(k.u==k2.u&&k.v==k2.v);
    q.focus=k;N::Result r;CHECK(N::Build(r,q)==N::Status::Ok);
    const auto& m=r.mesh;const auto tris=12*n*n+112*l;
    CHECK(m.indices.size()==3*tris&&m.vertices.size()==tris/2+2);
    std::map<K,unsigned> seen;unsigned id=0;std::vector<K> keys;
    for(auto pt:m.vertices){const auto key=Recover(pt.position,extent);CHECK(seen.emplace(key,id++).second);keys.push_back(key);}
    CHECK(keys==r.vertexKeys);
    if(l)
    {
        // All central 8x8 cells of the finest level use actual two-unit edge sections.
        for(int y=-8;y<=8;y+=2)for(int x=-8;x<=8;x+=2)
            CHECK(seen.count(Cube(f,extent,k.u+x,k.v+y))==1);
    }
    struct Use{int n,sign;};std::map<Edge,Use> edges;
    for(unsigned side=0;side<6;++side)
    {
        const auto fr=r.faces[side];long long area=0;
        CHECK(fr.indexCount==3*(2*n*n+(side==f?112*l:0)));
        for(unsigned t=fr.firstIndex;t<fr.firstIndex+fr.indexCount;t+=3)
        {
            const auto a=m.indices[t],b=m.indices[t+1],c=m.indices[t+2];
            for(auto p:{a,b,c}) CHECK(keys[p][side/2]==(side%2?-extent:extent));
            const auto axis=side/2, axis1=(axis+1)%3,axis2=(axis+2)%3;
            const auto& ka=keys[a];const auto& kb=keys[b];const auto& kc=keys[c];
            auto det=1LL*(kb[axis1]-ka[axis1])*(kc[axis2]-ka[axis2])-1LL*(kb[axis2]-ka[axis2])*(kc[axis1]-ka[axis1]);
            if(side%2)det=-det;
            CHECK(det>0);area+=det;
            for(const auto& p:{Edge{a,b},Edge{b,c},Edge{c,a}})
            {
                auto& e=edges[std::minmax(p.first,p.second)];++e.n;e.sign+=(p.first<p.second?1:-1);
            }
        }
        CHECK(area==8LL*extent*extent);
    }
    for(const auto& entry:edges)CHECK(entry.second.n==2&&entry.second.sign==0);
    CHECK(m.vertices.size()+tris==edges.size()+2);
}
int main()
{
    // Exhaustive 1-D certificate: axes are independent. Covers every supported N,
    // level count, signed integer key, and dyadic tie at every level, not a random sweep.
    std::size_t placements=0;
    for(unsigned n=8;n<=N::MaxCoarseCells;n+=2)for(unsigned l=1;l<=N::MaxLevels;++l)
    {
        const int extent=static_cast<int>(n<<l), base=2<<l, lim=extent-3*base;
        for(int key=-lim;key<=lim;key+=4)
        {
            ++placements;
            int parent=0;
            for(unsigned depth=0;depth<l;++depth)
            {
                const int step=base>>depth, c=N::Detail::ParentCentre(key,step);
                CHECK(c%step==0 && 2*std::abs(key-c)<=step);
                CHECK(depth ? std::abs(c-parent)<=step : std::abs(c)+3*step<=extent);
                if(depth)CHECK(c-2*step>=parent-4*step+step&&c+2*step<=parent+4*step-step);
                if(2*std::abs(key-c)==step)CHECK(std::abs(c)>std::abs(key));
                parent=c;
            }
            CHECK(parent==key);
        }
    }
    std::printf("moving focus placement: %zu legal axis placements verified\n",placements);
    N::Request q; q.levels=8;
    const int e=static_cast<int>(q.coarseCells<<q.levels);
    N::Focus k{8,-12};
    auto fail=[&](double u,double v){const auto before=k;CHECK(!N::SnapFocus(q,u,v,k));CHECK(k.u==before.u&&k.v==before.v);};
    fail(.75,0);fail(0,-.90);fail(std::numeric_limits<double>::quiet_NaN(),0);
    CHECK(N::SnapFocus(q,2./e,-2./e,k)&&k.u==4&&k.v==-4); // both ties round away from zero
    CHECK(N::SnapFocus(q,-2./e,2./e,k)&&k.u==-4&&k.v==4);
    CHECK(N::SnapFocus(q,.625,-.625,k)&&k.u==2560&&k.v==-2560);
    fail(std::nextafter(.625,1.0),0); // don't silently slide a camera far from its true target
    CHECK(!N::SnapDirection(q,{0,0,0},k));CHECK(!N::SnapDirection(q,{0,0,1},k));
    CHECK(!N::SnapDirection(q,{1,0,-1},k)); // cube border not supported
    CHECK(N::SnapDirection(q,{0,0,-std::numeric_limits<double>::max()},k)&&k.u==0&&k.v==0);
    CHECK(N::SnapDirection(q,{0,0,-std::numeric_limits<double>::denorm_min()},k)&&k.u==0&&k.v==0);
    for(unsigned f=0;f<6;++f)
    {
        Verify(8,1,f,3,-4,1+f); Verify(10,4,f,-62,43,13+f);
        Verify(16,8,f,515,-273,77+f);
    }
    Verify(32,12,2,106492,-106492,877); // conservative domain edge, max depth and mesh
    Verify(8,0,5,0,0,9);
    N::Result r;CHECK(N::Build(r,q)==N::Status::Ok);const auto* ptr=r.mesh.vertices.data();
    q.focus={2,4};CHECK(N::Build(r,q)==N::Status::InvalidInput&&r.mesh.vertices.data()==ptr);
    q.focus={std::numeric_limits<int>::min(),0};CHECK(N::Build(r,q)==N::Status::InvalidInput&&r.mesh.vertices.data()==ptr);
    q.focus={4,0};q.limits.maxTriangles=0;CHECK(N::Build(r,q)==N::Status::LimitExceeded&&r.mesh.vertices.data()==ptr);
    q.levels=0;CHECK(N::Build(r,q)==N::Status::InvalidInput&&r.mesh.vertices.data()==ptr);
    std::printf("snapped nested Earth passed %u checks\n",checks);
}
