#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cmath>
#include <cstdint>

// Camera-local precipitation only. A roof does not change the weather field or the rain outside.
// Mirrors AllWeatherJS's separation of ambient weather and local shelter, without a height-only roof table.
namespace WeatherShelter
{
    struct Vec { double x, y, z; };
    inline Vec operator+(Vec a, Vec b) { return {a.x+b.x,a.y+b.y,a.z+b.z}; }
    inline Vec operator-(Vec a, Vec b) { return {a.x-b.x,a.y-b.y,a.z-b.z}; }
    inline Vec operator*(Vec a, double s) { return {a.x*s,a.y*s,a.z*s}; }
    inline double Dot(Vec a, Vec b) { return a.x*b.x+a.y*b.y+a.z*b.z; }
    inline Vec Cross(Vec a, Vec b) { return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x}; }
    inline bool Finite(Vec v) { return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z); }

    struct Probe
    {
        std::array<Vec,5> origin{};
        Vec segment{}; // toward the source of the precipitation; t in (0,1]
    };
    inline Probe MakeProbe(Vec at, double metersPerUnit, double wx, double wz)
    {
        constexpr double fall=10.0, reach=128.0, footprint=.33, nearBias=.015;
        const double radius=footprint/metersPerUnit, height=reach/metersPerUnit;
        const double wind=std::hypot(wx,wz);
        const double windScale=wind>fall ? fall/wind : 1.;
        const Vec incoming={-wx*windScale/fall,1.,-wz*windScale/fall};
        at=at+incoming*(nearBias/metersPerUnit);
        return {{{at,at+Vec{radius,0,0},at+Vec{-radius,0,0},at+Vec{0,0,radius},at+Vec{0,0,-radius}}},
                incoming*height};
    }
    inline bool IntersectsSphere(const Probe& p, Vec center, double radius)
    {
        const double d2=Dot(p.segment,p.segment);
        if(!(d2>0)) return false;
        for(auto o:p.origin)
        {
            const Vec v=center-o;
            const Vec d=v-p.segment*std::clamp(Dot(v,p.segment)/d2,0.,1.);
            if(Dot(d,d)<=radius*radius) return true;
        }
        return false;
    }

    // Two-sided even for one-sided open roof surfaces. No inside/outside assumption.
    inline unsigned TriMask(const Probe& p, Vec a, Vec b, Vec c, unsigned covered=0)
    {
        Vec e=b-a, f=c-a, normal=Cross(e,f);
        const Vec h=Cross(p.segment,f);
        const double det=Dot(e,h);
        if(std::abs(det)<=1e-11*std::sqrt(Dot(normal,normal)*Dot(p.segment,p.segment))) return covered;
        const double inv=1./det;
        constexpr double eps=1.e-9;
        for(unsigned i=0;i<5;++i)
        {
            if(covered&(1u<<i)) continue;
            Vec v=p.origin[i]-a, q=Cross(v,e);
            double u=Dot(v,h)*inv, w=Dot(p.segment,q)*inv, t=Dot(f,q)*inv;
            if(u>=-eps && w>=-eps && u+w<=1.+eps && t>0. && t<=1.) covered|=1u<<i;
        }
        return covered;
    }
    // A pathological fallback mesh must not stall a frame. Untested surfaces are never considered covered.
    struct WorkBudget { std::uint32_t triangles=32768, nodes=65536; };
    // Local-space narrow-phase: reuse the validated static LOD0 meshlets when available.
    // Meshlet/mesh spheres reject only; they never imply coverage (holes and caves stay open).
    template<class Mesh>
    unsigned MeshMask(const Mesh& mesh, const Probe& p, unsigned covered, WorkBudget& budget)
    {
        const auto pos=[&](std::size_t i) { const auto& a=mesh.CpuVertices[i].Position; return Vec{a.x,a.y,a.z}; };
        const auto tri=[&](std::size_t a,std::size_t b,std::size_t c)
        {
            auto n=mesh.CpuVertices.size();
            if(a<n && b<n && c<n) covered=TriMask(p,pos(a),pos(b),pos(c),covered);
        };
        const auto& asset=mesh.MeshletLODs[0];
        if(!asset.Clusters.empty() && asset.Bounds.size()==asset.Meshlets.size())
        {
            const auto isNearby=[&](const auto& b) {
                return IntersectsSphere(p,{b.Center.X,b.Center.Y,b.Center.Z},double(b.Radius)+1.e-5);
            };
            for(const auto& cluster:asset.Clusters)
            {
                if(!budget.nodes) return covered;
                --budget.nodes;
                if(!isNearby(cluster.Bounds)) continue;
                for(std::size_t j=0;j<cluster.MeshletCount;++j)
                {
                    if(!budget.nodes) return covered;
                    --budget.nodes;
                    std::size_t k=std::size_t(cluster.MeshletOffset)+j;
                    if(k>=asset.Meshlets.size() || !isNearby(asset.Bounds[k])) continue;
                    const auto& ml=asset.Meshlets[k];
                    for(std::size_t i=0;i<ml.PrimitiveCount;++i)
                    {
                        if(!budget.triangles) return covered;
                        --budget.triangles;
                        auto bits=asset.Primitives[ml.PrimitiveOffset+i];
                        auto ix=[&](int lane){ return asset.Vertices[ml.VertexOffset+((bits>>(8*lane))&255u)]; };
                        tri(ix(0),ix(1),ix(2)); if(covered==31u) return covered;
                    }
                }
            }
        }
        else
        {
            const auto& ids=mesh.CpuIndices;
            const auto count=ids.empty()?mesh.CpuVertices.size():ids.size();
            for(std::size_t i=0;i+2<count;i+=3)
            {
                if(!budget.triangles) return covered;
                --budget.triangles;
                if(ids.empty()) tri(i,i+1,i+2); else tri(ids[i],ids[i+1],ids[i+2]);
                if(covered==31u) break;
            }
        }
        return covered;
    }
    inline unsigned BoxMask(const Probe& p,Vec extent,unsigned covered)
    {
        const auto axis=[](double o,double d,double h,double& enter,double& exit)
        {
            if(d==0.) return std::abs(o)<=h;
            double t0=(-h-o)/d, t1=(h-o)/d;
            if(t0>t1) std::swap(t0,t1);
            enter=std::max(enter,t0); exit=std::min(exit,t1); return exit>=enter;
        };
        for(int i=0;i<5;++i)
        {
            const Vec o=p.origin[i],d=p.segment;
            double enter=0.,exit=1.;
            if(axis(o.x,d.x,extent.x,enter,exit) && axis(o.y,d.y,extent.y,enter,exit) &&
               axis(o.z,d.z,extent.z,enter,exit) && exit>0.) covered|=1u<<i;
        }
        return covered;
    }
    inline float Exposure(unsigned covered)
    {
        // Weight the camera twice as heavily as the footprint's four edges.
        return (6-std::popcount(covered&31u)-int(covered&1u))/6.f;
    }
    struct State
    {
        bool valid=false;
        std::uint64_t epoch=0;
        double elapsed=0., units=1.;
        float exposure=1.f, target=1.f;
        Vec previous{};
        void Reset() { *this={}; }
    };
    template<class Query>
    float UpdateWith(State& s, double dt, Vec eye, double units, double wx, double wz, std::uint64_t epoch, Query&& query)
    {
        if(!Finite(eye)||!std::isfinite(units)||units<1e-6||units>1e6||!std::isfinite(wx)||!std::isfinite(wz))
        { s.Reset(); return 1.f; }
        dt=std::isfinite(dt)?std::clamp(dt,0.,1.):0.;
        const Vec move=(eye-s.previous)*units;
        const bool newScene=!s.valid || epoch!=s.epoch || units!=s.units;
        const bool cut=newScene || Dot(move,move)>16.;
        s.elapsed+=dt;
        if(newScene || s.elapsed>=.125)
        {
            s.target=Exposure(query(MakeProbe(eye,units,wx,wz)));
            s.elapsed=0; s.epoch=epoch; s.units=units;
        }
        // Repeated long jumps (fast flight) must not bypass the work budget. Drop the previous
        // roof rather than suppressing rain at a new, still untested position.
        else if(cut) s.target=1.f;
        if(cut || s.target==0.f) s.exposure=s.target;
        else    s.exposure+=float(-std::expm1(-dt/.075))*(s.target-s.exposure);
        s.previous=eye; s.valid=true;
        return s.exposure;
    }
}
