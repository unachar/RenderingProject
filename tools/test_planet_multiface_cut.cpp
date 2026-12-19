// c++ -std=c++17 -O2 -Wall -Wextra -Werror -pedantic -Isource tools/test_planet_multiface_cut.cpp -o /tmp/planet_multiface_cut && /tmp/planet_multiface_cut
#include "rendering/field/planetmultifacecut.h"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <map>

namespace C=UnifiedField::PlanetMultiFaceCut;
using V=UnifiedField::Vec3;
using K=std::array<int,3>;
using Cells=std::vector<C::Cell>;
static unsigned checks=0;
static void check(bool result,const char* expr,int line)
{
    ++checks;
    if(!result){ std::fprintf(stderr,"planet_multiface_cut: line %d: %s\n",line,expr); std::exit(1); }
}
#define CHECK(...) check((__VA_ARGS__),#__VA_ARGS__,__LINE__)
static bool same(const Cells& a,const Cells& b)
{
    if(a.size()!=b.size()) return false;
    for(std::size_t i=0;i<a.size();++i)
    {
        const auto& x=a[i]; const auto& y=b[i];
        if(x.face!=y.face||x.u!=y.u||x.v!=y.v||x.step!=y.step||x.level!=y.level) return false;
    }
    return true;
}
static void verify(const Cells& cells,unsigned coarse,unsigned levels,V d,bool testFocus)
{
    // Independent per-face coverage raster + exact unit-segment incidence in
    // cube coordinates; also covers perpendicular face boundaries and T joins.
    const int n=static_cast<int>(coarse<<levels);
    std::vector<unsigned char> cover(std::size_t(6)*n*n);
    struct Incidence{int count=0,minLevel=100,maxLevel=-1;};
    std::map<std::pair<K,K>,Incidence> edges;
    std::array<bool,6> finest{};
    for(const C::Cell& c:cells)
    {
        const int f=int(c.face);
        CHECK(f>=0&&f<6&&c.level<=levels&&c.step==(2<<int(levels-c.level)));
        CHECK(c.u>=-n&&c.u+c.step<=n&&c.v>=-n&&c.v+c.step<=n);
        CHECK((c.u+n)%c.step==0&&(c.v+n)%c.step==0);
        finest[std::size_t(f)]|=c.level==levels;
        for(int v=(c.v+n)/2;v<(c.v+n+c.step)/2;++v)
            for(int u=(c.u+n)/2;u<(c.u+n+c.step)/2;++u)
                CHECK(cover[(std::size_t(f)*n+v)*n+u]++==0);
        auto add=[&](int u,int v,int du,int dv){
            K a=UnifiedField::PlanetClosedEarth::Detail::Key(c.face,n,u,v);
            K b=UnifiedField::PlanetClosedEarth::Detail::Key(c.face,n,u+du,v+dv);
            if(b<a) std::swap(a,b);
            auto& e=edges[{a,b}]; ++e.count;
            e.minLevel=std::min(e.minLevel,int(c.level));
            e.maxLevel=std::max(e.maxLevel,int(c.level));
        };
        for(int i=0;i<c.step;i+=2)
        {
            add(c.u+i,c.v,2,0); add(c.u+i,c.v+c.step,2,0);
            add(c.u,c.v+i,0,2); add(c.u+c.step,c.v+i,0,2);
        }
    }
    for(auto v:cover) CHECK(v==1);
    for(const auto& e:edges) CHECK(e.second.count==2&&e.second.maxLevel-e.second.minLevel<=1);
    if(testFocus)
    {
        const bool expected[]={d.x>0,d.x<0,d.y>0,d.y<0,d.z>0,d.z<0};
        for(std::size_t i=0;i<6;++i) CHECK(finest[i]==expected[i]);
    }
}
int main()
{
    Cells c,other;
    std::size_t minCount=20000,maxCount=0;
    for(int x=-1;x<=1;++x) for(int y=-1;y<=1;++y) for(int z=-1;z<=1;++z)
    {
        if(x==0&&y==0&&z==0) continue;
        V d{double(x),double(y),double(z)};
        CHECK(C::Build(5,3,d,c)==C::Status::Ok);
        verify(c,5,3,d,true);
        minCount=std::min(minCount,c.size()); maxCount=std::max(maxCount,c.size());
        CHECK(C::Build(5,3,d,other,c.size())==C::Status::Ok&&same(c,other));
        CHECK(C::Build(5,3,d,other,c.size()-1)==C::Status::LimitExceeded&&same(c,other));
    }
    for(const auto d:std::array<V,4>{{{1,0,.99999},{.99999,0,1},{.0625,-1,-.195},{-1,.02,-.999}}})
    {
        CHECK(C::Build(3,4,d,c)==C::Status::Ok); verify(c,3,4,d,false);
    }
    CHECK(C::Build(2,0,{0,0,1},c)==C::Status::Ok&&c.size()==24); verify(c,2,0,{0,0,1},false);
    const auto saved=c;
    CHECK(C::Build(0,0,{1,0,0},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(33,0,{1,0,0},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(1,13,{1,0,0},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(1,0,{0,0,0},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(1,0,{1,0,std::numeric_limits<double>::infinity()},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(1,0,{std::numeric_limits<double>::quiet_NaN(),0,1},c)==C::Status::InvalidInput&&same(c,saved));
    CHECK(C::Build(1,0,{1,0,0},c,0)==C::Status::LimitExceeded&&same(c,saved));
    CHECK(C::Build(32,12,{1,1,1},c)==C::Status::Ok);
    const auto largest=c.size();
    const auto max=std::numeric_limits<double>::max(),tiny=std::numeric_limits<double>::min();
    CHECK(C::Build(32,12,{max,max,max},other)==C::Status::Ok&&same(c,other));
    CHECK(C::Build(32,12,{tiny,tiny,tiny},other)==C::Status::Ok&&same(c,other));
    std::printf("planet_multiface_cut PASS checks=%u focus26[coarse5,l3]=%zu..%zu cells, coarse32,l12 corner=%zu\n",checks,minCount,maxCount,largest);
}
