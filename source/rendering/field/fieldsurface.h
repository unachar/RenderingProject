#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <unordered_map>
#include <utility>
#include <vector>

// Bounded CPU reference surface for negative-inside implicit fields. Each cell
// uses the same six tetrahedra; co-oriented tiles with matching spacing and
// identical lattice samples split their common faces identically. This is not
// a transition mesh for mixed LODs. Produce coordinates local to a chunk/planet.
// The extracted surface is the piecewise-linear reconstruction of lattice
// samples. Sub-cell pockets with no sign change at the corners are not resolved.
// Do not pass an unsigned distance or raw non-negative density (use iso-density).
namespace FieldSurface
{
struct Vec3 { double x, y, z; };
struct Grid { Vec3 min, max; std::uint32_t cellsX, cellsY, cellsZ; };
struct Vertex { Vec3 position, normal; };
struct Mesh { std::vector<Vertex> vertices; std::vector<std::uint32_t> indices; };
struct Limits
{
    std::uint32_t maxCells = 64u * 64u * 64u;
    std::uint32_t maxVertices = 262144u;
    std::uint32_t maxTriangles = 524288u;
};
enum class Status { Ok, InvalidGrid, InvalidSample, LimitExceeded };

namespace detail
{
using Id = std::uint32_t;
inline bool finite(Vec3 v) { return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z); }
inline Vec3 sub(Vec3 a, Vec3 b) { return {a.x-b.x, a.y-b.y, a.z-b.z}; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y*b.z-a.z*b.y, a.z*b.x-a.x*b.z, a.x*b.y-a.y*b.x}; }
inline double dot(Vec3 a, Vec3 b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
inline double magnitudeScale(Vec3 p)
{
    return (std::max)({std::abs(p.x),std::abs(p.y),std::abs(p.z)});
}
inline Vec3 unit(Vec3 p)
{
    const double s = magnitudeScale(p);
    if (!(s>0.0) || !std::isfinite(s)) return {};
    p = {p.x/s,p.y/s,p.z/s};
    const double n=std::sqrt(dot(p,p));
    return {p.x/n,p.y/n,p.z/n};
}
inline double axis(double lo, double hi, Id i, Id n)
{
    if (i==0) return lo;
    if (i==n) return hi;
    return lo + (hi-lo)*(static_cast<double>(i)/n);
}

inline double edgeFraction(double a, double b)
{
    const double fa=std::abs(a), fb=std::abs(b);
    const double s=(std::max)(fa,fb);
    return (fa/s)/((fa/s)+(fb/s));
}

inline Vec3 triangleNormal(Vec3 a, Vec3 b, Vec3 c)
{
    return unit(cross(unit(sub(b,a)),unit(sub(c,a))));
}

// Shared by regular grids and conforming adaptive tetrahedra. The caller
// supplies canonical welded edge vertices and a bounded triangle sink.
// Keep signed-zero classified as air in the mask supplied by both paths.
template<class Tet, class Point, class VertexOnEdge, class Emit>
void polygonizeTet(const Tet& tet, const Id* corners, unsigned mask, const Point& point,
                    const VertexOnEdge& vertex, const Emit& tri)
{
    Id in[4]={}, air[4]={}; unsigned ni=0,na=0;
    for(Id j:tet) { if(mask&(1u<<j)) in[ni++]=corners[j]; else air[na++]=corners[j]; }
    if (!ni || !na) return;
    const Vec3 dir=unit(sub(point(air[0]),point(in[0])));
    if (ni==2) {
        const Id a=vertex(in[0],air[0]), b=vertex(in[0],air[1]),
                 c=vertex(in[1],air[1]), d=vertex(in[1],air[0]);
        tri(a,b,c,dir); tri(a,c,d,dir);
    } else {
        const Id pivot=ni==1?in[0]:air[0];
        const Id* other=ni==1?air:in;
        const Id a=vertex(pivot,other[0]), b=vertex(pivot,other[1]), c=vertex(pivot,other[2]);
        tri(a,b,c,dir);
    }
}

// Shared arithmetic for one regular continuous-field gradient. The caller
// chooses whether a zero probe result can share a per-face fallback normal.
template<class Sample>
Status probeNormal(Sample& sample, Vec3 origin, Vec3 h, Vec3& normal)
{
    std::array<Vec3,6> probes; probes.fill(origin);
    probes[0].x+=h.x; probes[1].x-=h.x; probes[2].y+=h.y;
    probes[3].y-=h.y; probes[4].z+=h.z; probes[5].z-=h.z;
    std::array<double,6> f={}; double scale=0;
    for(unsigned i=0;i<6;++i){
        if (!finite(probes[i])) return Status::InvalidGrid;
        f[i]=sample(probes[i]); if(!std::isfinite(f[i])) return Status::InvalidSample;
        scale=(std::max)(scale,std::abs(f[i]));
    }
    auto deriv=[&](unsigned k,double d){
        return d>0 && scale>0 ? (f[k]/scale-f[k+1]/scale)/d : 0.0;
    };
    normal=unit({deriv(0,probes[0].x-probes[1].x),deriv(2,probes[2].y-probes[3].y),
                 deriv(4,probes[4].z-probes[5].z)});
    return Status::Ok;
}

inline void fallbackFaceNormals(Mesh& mesh)
{
    for(std::size_t i=0;i<mesh.indices.size();i+=3){
        Vertex& a=mesh.vertices[mesh.indices[i]], &b=mesh.vertices[mesh.indices[i+1]], &c=mesh.vertices[mesh.indices[i+2]];
        if(magnitudeScale(a.normal)>0 && magnitudeScale(b.normal)>0 && magnitudeScale(c.normal)>0) continue;
        const Vec3 n=triangleNormal(a.position,b.position,c.position);
        for(Vertex* v:{&a,&b,&c}) if(magnitudeScale(v->normal)==0.0) v->normal=n;
    }
}

template<class Sample, class ProbeOrigin>
Status finishMesh(Mesh& mesh, Sample&& sample, Vec3 h, const ProbeOrigin& probeOrigin)
{
    constexpr auto maxId=(std::numeric_limits<Id>::max)();
    // Tangential contacts exactly at a lattice point/line do not form a face.
    // Compact such vertices before evaluating the normals.
    std::vector<Id> remap(mesh.vertices.size(),maxId);
    for (Id i:mesh.indices) remap[i]=0;
    Id used=0;
    for(Id i=0;i<mesh.vertices.size();++i) if(remap[i]!=maxId) {
        remap[i]=used; mesh.vertices[used++]=mesh.vertices[i];
    }
    mesh.vertices.resize(used);
    for(Id& i:mesh.indices) i=remap[i];
    bool needsFaceNormal=false;
    for(Vertex& v:mesh.vertices){
        Vec3 n;
        const auto status=probeNormal(sample,probeOrigin(v.position),h,n);
        if(status!=Status::Ok) return status;
        v.normal=n;
        needsFaceNormal |= magnitudeScale(n)==0.0;
    }
    // Avoid a second face walk on regular fields. At a singular zero set
    // (no unique normal) choose the first outward face deterministically.
    if(needsFaceNormal) fallbackFaceNormals(mesh);
    return Status::Ok;
}
}

// sample must be a deterministic continuous scalar field in the grid and a
// one-cell halo (normals use central differences 1/128 cell on each axis).
// Outward geometric winding: cross(v1-v0, v2-v0) points from solid to air.
// On validation/budget failure out is empty, never a partial chunk.
template<class Sample>
Status Extract(const Grid& grid, Sample&& sample, Mesh& out, const Limits& limits = {})
{
    using namespace detail;
    out = {};
    const Vec3 span=sub(grid.max,grid.min);
    const Id nx=grid.cellsX, ny=grid.cellsY, nz=grid.cellsZ;
    if (!nx || !ny || !nz || !finite(grid.min) || !finite(grid.max) ||
        !finite(span) || !(span.x>0 && span.y>0 && span.z>0))
        return Status::InvalidGrid;
    if (nx>limits.maxCells/ny || static_cast<std::uint64_t>(nx)*ny>limits.maxCells/nz)
        return Status::LimitExceeded;
    // Low-level indices and keys are 32-bit. Test before multiplying so no
    // user-supplied dimensions can wrap the allocation size.
    const auto sx=std::uint64_t(nx)+1, sy=std::uint64_t(ny)+1, sz=std::uint64_t(nz)+1;
    constexpr auto maxId=(std::numeric_limits<Id>::max)();
    if (sx>maxId/sy || sx*sy>maxId/sz) return Status::LimitExceeded;
    const Id row=static_cast<Id>(sx), slab=static_cast<Id>(sx*sy);
    const std::size_t samples=static_cast<std::size_t>(sx*sy*sz);
    std::vector<double> density;
    if (samples>density.max_size()) return Status::LimitExceeded;

    std::vector<double> ax(row), ay(sy), az(sz);
    auto makeAxis=[](std::vector<double>& arr,double lo,double hi,Id n){
        for(Id i=0;i<=n;++i){
            arr[i]=axis(lo,hi,i,n);
            if (i && !(arr[i]>arr[i-1])) return false;
        }
        return true;
    };
    if (!makeAxis(ax,grid.min.x,grid.max.x,nx) || !makeAxis(ay,grid.min.y,grid.max.y,ny)
        || !makeAxis(az,grid.min.z,grid.max.z,nz)) return Status::InvalidGrid;
    auto point=[&](Id i)->Vec3 { return {ax[i%row],ay[(i%slab)/row],az[i/slab]}; };
    density.resize(samples);
    for(Id z=0;z<=nz;++z) for(Id y=0;y<=ny;++y) for(Id x=0;x<=nx;++x){
        const double f=sample(Vec3{ax[x],ay[y],az[z]});
        if (!std::isfinite(f)) return Status::InvalidSample;
        density[z*slab+y*row+x]=f;
    }

    Mesh mesh;
    std::unordered_map<std::uint64_t,Id> edges;
    Status status=Status::Ok;
    auto vertex=[&](Id a,Id b)->Id{
        if (a>b) std::swap(a,b);
        if (density[a]==0.0) b=a;
        else if (density[b]==0.0) a=b;
        const auto key=(std::uint64_t(a)<<32)|b;
        const auto it=edges.find(key); if (it!=edges.end()) return it->second;
        if (mesh.vertices.size()>=limits.maxVertices) {status=Status::LimitExceeded;return 0;}
        Vec3 p=point(a);
        if (a!=b) {
            const double t=edgeFraction(density[a],density[b]);
            const Vec3 q=point(b);
            p={p.x+(q.x-p.x)*t,p.y+(q.y-p.y)*t,p.z+(q.z-p.z)*t};
        }
        const auto ix=static_cast<Id>(mesh.vertices.size());
        edges.emplace(key,ix); mesh.vertices.push_back({p,{}});
        return ix;
    };
    auto tri=[&](Id a,Id b,Id c,Vec3 toAir){
        if (status!=Status::Ok || a==b || b==c || c==a) return;
        const Vec3 va=mesh.vertices[a].position;
        const Vec3 n=triangleNormal(va,mesh.vertices[b].position,mesh.vertices[c].position);
        if (magnitudeScale(n)==0.0) return;
        if (dot(n,toAir)<0) std::swap(b,c);
        if (mesh.indices.size()/3>=limits.maxTriangles) {status=Status::LimitExceeded;return;}
        mesh.indices.insert(mesh.indices.end(),{a,b,c});
    };
    // Freudenthal decomposition around the low-to-high diagonal.
    static constexpr Id tet[6][4]={{0,1,3,7},{0,1,5,7},{0,2,3,7},
                                   {0,2,6,7},{0,4,5,7},{0,4,6,7}};
    for(Id z=0;z<nz;++z) for(Id y=0;y<ny;++y) for(Id x=0;x<nx;++x){
        const Id i=z*slab+y*row+x;
        const Id corners[8]={i,i+1,i+row,i+row+1,i+slab,i+slab+1,i+slab+row,i+slab+row+1};
        unsigned mask=0;
        for(Id j=0;j<8;++j) mask|=unsigned(density[corners[j]]<0.0)<<j;
        if (mask==0 || mask==255) continue;
        for(const auto& t:tet){
            polygonizeTet(t,corners,mask,point,vertex,tri);
            if (status!=Status::Ok) return status;
        }
    }
    const Vec3 h={span.x/nx/128.0,span.y/ny/128.0,span.z/nz/128.0};
    const auto finished=finishMesh(mesh,sample,h,[](Vec3 p) { return p; });
    if (finished!=Status::Ok) return finished;
    out=std::move(mesh); return Status::Ok;
}
}
