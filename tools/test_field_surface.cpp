#ifdef NDEBUG
#error This standalone test requires assertions to be enabled.
#endif

// Portable, dependency-free regression tests for the reference extractor.
#include "../source/rendering/field/fieldsurface.h"
#include <cassert>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <iostream>

namespace S = FieldSurface;
using P = S::Vec3;
static P diff(P a,P b){return {a.x-b.x,a.y-b.y,a.z-b.z};}
static P cross(P a,P b){return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
static double dot(P a,P b){return a.x*b.x+a.y*b.y+a.z*b.z;}
static void valid(const S::Mesh& m) {
    assert(m.indices.size()%3==0);
    for(auto i:m.indices) assert(i<m.vertices.size());
    for(const auto& v:m.vertices) assert(std::abs(dot(v.normal,v.normal)-1)<1.e-7);
}
int main() {
    S::Grid g{{-1,-1,-1},{1,1,1},16,16,16}; S::Mesh m;
    auto sphere=[](P p){return dot(p,p)-.534;};
    assert(S::Extract(g,sphere,m)==S::Status::Ok); valid(m);
    assert(!m.indices.empty());
    std::map<std::pair<unsigned,unsigned>,unsigned> counts;
    std::map<std::pair<unsigned,unsigned>,int> oriented;
    for(size_t i=0;i<m.indices.size();i+=3) {
        auto a=m.vertices[m.indices[i]].position,b=m.vertices[m.indices[i+1]].position,c=m.vertices[m.indices[i+2]].position;
        assert(dot(cross(diff(b,a),diff(c,a)),a)>0);
        for(int j=0;j<3;++j) {auto x=m.indices[i+j], y=m.indices[i+(j+1)%3]; int side=x<y?1:-1;
           if(x>y) std::swap(x,y);
           ++counts[{x,y}]; oriented[{x,y}]+=side;}
    }
    for(auto e:counts) assert(e.second==2 && oriented[e.first]==0);
    for(const auto& v:m.vertices) {
        assert(dot(v.normal,v.position)>.70);
        assert(std::abs(sphere(v.position))<.018);
    }
    const auto ids=m.indices; assert(S::Extract(g,sphere,m)==S::Status::Ok && ids==m.indices);
    auto exact=[](P p){return p.x;};
    assert(S::Extract(g,exact,m)==S::Status::Ok);valid(m); assert(m.indices.size()==16u*16u*6u);
    assert(m.vertices.size()==17u*17u);
    for(const auto& v:m.vertices) assert(v.position.x==0 && v.normal.x>.99999);
    // Matching same-resolution chunks have identical face-crossing positions and normals.
    auto curve=[](P p){return p.y+.35*p.z*p.z-.11;};
    using Key=std::tuple<double,double>;
    auto seam=[&](S::Grid tile){S::Mesh tmp; std::map<Key,P> r;
        assert(S::Extract(tile,curve,tmp)==S::Status::Ok);
        for(auto v:tmp.vertices)if(v.position.x==0)r[{v.position.y,v.position.z}]=v.normal;
        return r;};
    auto left=seam({{-1,-1,-1},{0,1,1},8,16,16});
    auto right=seam({{0,-1,-1},{1,1,1},8,16,16});
    assert(left.size()>10 && left.size()==right.size());
    for(auto v:left){assert(right.count(v.first)); assert(dot(v.second,right.at(v.first))>.999999);}
    // Ties on a corner/edge which are not part of a face leave no orphans.
    assert(S::Extract(g,[](P p){return p.x+p.y+p.z-3.;},m)==S::Status::Ok);
    assert(m.indices.empty() && m.vertices.empty());
    // Opposite-sign extreme values would overflow the naive (f0 - f1).
    S::Grid unit{{0,0,0},{1,1,1},1,1,1};
    const double huge=std::numeric_limits<double>::max();
    assert(S::Extract(unit,[huge](P p){return (2.*p.x-1.)*huge;},m)==S::Status::Ok);
    valid(m); assert(!m.indices.empty());
    for(auto v:m.vertices) assert(v.position.x==.5 && v.normal.x>.999);
    // All 256 cube sign patterns; a smooth trilinear field exercises every tetra case.
    for(unsigned mask=0;mask<256;++mask){
        auto trilinear=[mask](P p){
            double f=0;
            for(unsigned i=0;i<8;++i) f+=((mask&(1u<<i))?-1.:1.)*
                ((i&1)?p.x:1.-p.x)*((i&2)?p.y:1.-p.y)*((i&4)?p.z:1.-p.z);
            return f;
        };
        assert(S::Extract(unit,trilinear,m)==S::Status::Ok); valid(m);
        for(size_t i=0;i<m.indices.size();i+=3){
            auto a=m.vertices[m.indices[i]].position,b=m.vertices[m.indices[i+1]].position,c=m.vertices[m.indices[i+2]].position;
            auto n=cross(diff(b,a),diff(c,a)); assert(dot(n,n)>0);
        }
    }
    // A non-finite normal probe must discard all partially generated geometry.
    assert(S::Extract(unit,[](P p){
        return (p.y<0)?std::numeric_limits<double>::infinity():p.x-.5;
    },m)==S::Status::InvalidSample);
    assert(m.indices.empty() && m.vertices.empty());
    size_t calls=0; assert(S::Extract(g,[&](P){++calls;return 1.;},m)==S::Status::Ok);
    assert(calls==17*17*17 && m.indices.empty());
    S::Limits lim; lim.maxVertices=8; assert(S::Extract(g,sphere,m,lim)==S::Status::LimitExceeded);
    assert(m.indices.empty() && m.vertices.empty());
    lim=S::Limits{};lim.maxTriangles=1;assert(S::Extract(g,sphere,m,lim)==S::Status::LimitExceeded);
    g.cellsX=~uint32_t(0);calls=0;assert(S::Extract(g,[&](P){++calls;return 1.;},m)==S::Status::LimitExceeded && !calls);
    g.cellsX=0;assert(S::Extract(g,sphere,m)==S::Status::InvalidGrid);
    g.cellsX=8;g.max.x=g.min.x;assert(S::Extract(g,sphere,m)==S::Status::InvalidGrid);
    g.max.x=1;assert(S::Extract(g,[](P){return std::numeric_limits<double>::quiet_NaN();},m)==S::Status::InvalidSample);
    std::cout<<"field surface: geometry, winding, manifold, seam, limits and invalid inputs passed\n";
}
