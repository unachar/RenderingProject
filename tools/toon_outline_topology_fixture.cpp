#include "main.h"
#include "toonoutlinemode.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <random>
namespace cur {
#include "current.h"
}
namespace legacy {
#include "legacy.h"
}
namespace stats { bool on; size_t n,bytes; }
void* operator new(size_t n) {
    if (stats::on) {++stats::n;stats::bytes+=n;}
    if (void* p=std::malloc(n?n:1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept {std::free(p);}
void operator delete(void* p,size_t) noexcept {std::free(p);}
struct Vertex {XMFLOAT3 Position,Normal;uint32_t bone[4],uv,pad;};
static_assert(sizeof(Vertex)==48);
using V=std::vector<Vertex>;
using I=std::vector<unsigned>;
struct Mesh {V v; I i;};
struct Out {std::array<V,4> v; std::array<I,4> i;};
struct Result {size_t calls,bytes; double us;};
[[noreturn]] void bad(const char* msg) {std::fprintf(stderr,"%s\n",msg);std::abort();}
template<bool Before> Result generate(const Mesh& m,Out& out) {
    stats::n=stats::bytes=0;
    auto t=std::chrono::steady_clock::now();
    stats::on=true;
    {
#ifndef TEST_BASELINE
        cur::ToonOutlineMeshBuilder builder(m.v,m.i);
#endif
        for(int k=0;k<4;++k) {
            auto mode=static_cast<ToonOutlineMeshMode>(k);
            if constexpr(Before) legacy::BuildTeoMesh(m.v,m.i,out.v[k],out.i[k],mode);
#ifdef TEST_BASELINE
            else cur::BuildTeoMesh(m.v,m.i,out.v[k],out.i[k],mode);
#else
            else builder.Build(out.v[k],out.i[k],mode);
#endif
        }
    }
    stats::on=false;
    return {stats::n,stats::bytes,std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-t).count()};
}
uint64_t checked=0, checkedIndices=0;
void compare(const Out& a,const Out& b) {
    for(int k=0;k<4;++k){
        if(a.i[k]!=b.i[k] || a.v[k].size()!=b.v[k].size() ||
           (!a.v[k].empty() && std::memcmp(a.v[k].data(),b.v[k].data(),a.v[k].size()*sizeof(Vertex)))) bad("ordered mesh mismatch");
        checked+=a.v[k].size();checkedIndices+=a.i[k].size();
    }
}
Vertex vertex(float x,float y,float z,unsigned tag) {return {{x,y,z},{.125f*(tag%7),1,.25f}, {tag,tag+1,tag+2,tag+3},tag*11,tag^321};}
Mesh grid(unsigned n){
    Mesh m;
    for(unsigned y=0;y<=n;++y)for(unsigned x=0;x<=n;++x)
        m.v.push_back(vertex(float(x),float(y),((x/5+y/7)%2)*1.25f,x+(n+1)*y));
    for(unsigned y=0;y<n;++y)for(unsigned x=0;x<n;++x){
        auto a=x+y*(n+1),b=a+1,c=a+n+1,d=c+1;
        m.i.insert(m.i.end(),{a,c,b,b,c,d});
    }return m;
}
void customOptions(){
    Mesh m=grid(7);
    // Add a seam between almost-coincident vertices, duplicate faces and a short trailing index.
    m.v.push_back(m.v[0]); m.v.back().Position.x += .0011f;
    m.i.insert(m.i.end(),{unsigned(m.v.size()-1),1,8,0,1,8,0,1,8,UINT32_MAX});
#ifndef TEST_BASELINE
    cur::ToonOutlineMeshBuilder cached(m.v,m.i);
#endif
    for(unsigned k=0;k<144;++k){
        float angles[]={-20.f,0.f,50.f,90.f,180.f,220.f};
        float welds[]={.001f,.001f,0.f,.003f,-1.f,.003f};
        bool boundary=(k&1)!=0, hard=(k&2)!=0;
        float angle=angles[(k/4)%6], weld=welds[(k/24)%6], minLength=k%7==0?1.f:.0002f;
        legacy::ToonOutlineOptions lo{boundary,hard,angle,weld,minLength};
        cur::ToonOutlineOptions co{boundary,hard,angle,weld,minLength};
        Out a,b;
        legacy::BuildTeoMesh(m.v,m.i,a.v[0],a.i[0],lo);
        cur::BuildTeoMesh(m.v,m.i,b.v[0],b.i[0],co);
        compare(a,b);
#ifndef TEST_BASELINE
        cached.Build(b.v[0],b.i[0],co);
        compare(a,b);
#endif
    }
}
int main(){
    customOptions();
    std::mt19937 rng(12021);
    for(unsigned k=0;k<384;++k){
        Mesh m;
        unsigned count=rng()%45;
        for(unsigned n=0;n<count;++n){
            m.v.push_back(vertex(float(rng()%4)+float(rng()%8)*.0003f,
                                 float(rng()%4),float(rng()%6)*.5f,n));
            if(n && !(n%7)) m.v.back().Position=m.v.front().Position;
        }
        for(unsigned n=rng()%230;n;--n)m.i.push_back(rng()%(count+4));
        if(count>=3 && k%3==0)m.i.insert(m.i.end(),{0,1,2,0,1,2,0,1,2});
        Out a,b;
        for(auto* o:{&a,&b})for(int i=0;i<4;++i){o->v[i].push_back(vertex(1,1,1,7));o->i[i].push_back(999);}
        generate<true>(m,a);generate<false>(m,b);compare(a,b);
    }
    Mesh m=grid(64); vector<double> before,after;
    Result r1{},r2{};
    for(int r=0;r<11;++r){
        Out a,b;
        if(r%2){r2=generate<false>(m,b);r1=generate<true>(m,a);}
        else {r1=generate<true>(m,a);r2=generate<false>(m,b);}
        compare(a,b);
        if(r){before.push_back(r1.us);after.push_back(r2.us);}
    }
    std::sort(before.begin(),before.end());std::sort(after.begin(),after.end());
    std::printf("144 custom cases + 384 mixed fixtures + 8192-triangle grid; %llu vertex / %llu index comparisons; allocations %zu -> %zu, requested bytes %zu -> %zu; median %.1f -> %.1f us\n",
      (unsigned long long)checked,(unsigned long long)checkedIndices,r1.calls,r2.calls,r1.bytes,r2.bytes,before[5],after[5]);
    std::fflush(stdout);
    if(r2.calls*10>=r1.calls*7 || r2.bytes*10>=r1.bytes*9)bad("topology work budget");
}
