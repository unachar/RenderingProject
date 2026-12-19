#pragma once

#include "planetnestedearth.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <numeric>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

// Exact, bounded CPU overlay for ONE canonical cube-face chart. Coordinates are
// integer numerators in a common cube extent; rebase/rescale different chart
// resolutions exactly before calling. Each input must tile the same rectangle,
// CCW, with conforming edges (winding outside the rectangle is zero).
// Axis/aligned dyadic triangles and the stitched half-edge fans have primitive
// edge directions in {0, +/-1/2, +/-1, +/-2, vertical}. The determinant of two
// such primitive directions is 0,1,2,3,4 or 5 in magnitude. Thus ALL vertices
// of their polygonal intersections are on a 1/60 grid, including crossings
// where neither side has an existing vertex. No welding epsilon, float
// geometry or compiler-specific 128-bit integer arithmetic is needed.
//
// xy60 stores a chart coordinate, NOT a camera-space vertex. The associated
// triangle indices and exact chart barycentrics are sufficient to lift to each
// input separately. For radial intersection with a planar world triangle use
// perspective-correct weights (chart weights divided by that vertex's positive
// face-axis depth, then normalized), not a linear mix of world positions.
// This is geometric correspondence only, not a conservative floating-point
// screen-space error bound, motion vector, or render-publication decision.
namespace UnifiedField::PlanetAngularOverlay
{
    using I=std::int64_t;
    inline constexpr int Scale=60,MaxExtent=131072;
    inline constexpr unsigned MaxTriangles=4096,MaxPieces=32768,MaxPairChecks=MaxTriangles*MaxTriangles;
    struct Point { int x{},y{}; bool operator==(const Point&)const=default; };
    struct Rect {Point lo{},hi{};};
    struct Triangle {std::array<Point,3> xy{};};
    struct Piece {unsigned oldTriangle{},newTriangle{};std::array<Point,3> xy60{};bool operator==(const Piece&)const=default;};
    struct Overlay {std::vector<Piece> pieces;};
    struct Weights {std::array<I,3> num{};I den{};};
    struct Limits {unsigned maxPieces=MaxPieces,maxPairChecks=MaxPairChecks;};
    enum class Status {Ok,InvalidInput,InvalidTiling,UnsupportedSlope,LimitExceeded};
    namespace Detail
    {
        inline bool coord(Point p,int m=MaxExtent) noexcept
        {return p.x>=-m&&p.x<=m&&p.y>=-m&&p.y<=m;}
        inline bool less(Point a,Point b) noexcept
        {return a.x<b.x||(a.x==b.x&&a.y<b.y);}
        inline Point sub(Point a,Point b) noexcept {return {a.x-b.x,a.y-b.y};}
        inline I cross(Point a,Point b) noexcept {return I(a.x)*b.y-I(a.y)*b.x;}
        inline I turn(Point a,Point b,Point c) noexcept {return cross(sub(b,a),sub(c,a));}
        inline Point scaled(Point p) noexcept {return {Scale*p.x,Scale*p.y};}
        inline bool onChart(Point p,Rect r) noexcept
        {return p.x>=r.lo.x&&p.y>=r.lo.y&&p.x<=r.hi.x&&p.y<=r.hi.y;}
        inline Point primitive(Point a,Point b) noexcept
        {
            const auto v=sub(b,a);const int g=std::gcd(v.x,v.y);
            return g?Point{v.x/g,v.y/g}:Point{};
        }
        struct Edge {Point a,b;int sign;};
        struct Run {int side,lo,hi;};
        inline Status tiling(std::span<const Triangle> tris,Rect r)
        {
            std::vector<Edge> inside;std::vector<Run> border;
            inside.reserve(3*tris.size());border.reserve(3*tris.size());
            I area=0;
            for(const auto& t:tris)
            {
                for(auto p:t.xy)if(!onChart(p,r))return Status::InvalidInput;
                const I faceArea=turn(t.xy[0],t.xy[1],t.xy[2]);
                if(faceArea<=0)return Status::InvalidTiling;
                area+=faceArea;
                for(unsigned e=0;e<3;++e)
                {
                    const Point a=t.xy[e],b=t.xy[(e+1)%3],d=primitive(a,b);
                    if(std::abs(d.x)>2||std::abs(d.y)>2)return Status::UnsupportedSlope;
                    int side=-1,lo=0,hi=0;
                    if(a.y==r.lo.y&&b.y==a.y){side=0;lo=a.x;hi=b.x;}
                    else if(a.x==r.hi.x&&b.x==a.x){side=1;lo=a.y;hi=b.y;}
                    else if(a.y==r.hi.y&&b.y==a.y){side=2;lo=b.x;hi=a.x;}
                    else if(a.x==r.lo.x&&b.x==a.x){side=3;lo=b.y;hi=a.y;}
                    if(side>=0)
                    {
                        if(lo>=hi)return Status::InvalidTiling;
                        border.push_back({side,lo,hi});
                    }
                    else inside.push_back(less(a,b)?Edge{a,b,1}:Edge{b,a,-1});
                }
            }
            if(area!=2*I(r.hi.x-r.lo.x)*(r.hi.y-r.lo.y))return Status::InvalidTiling;
            std::sort(inside.begin(),inside.end(),[](Edge a,Edge b){return less(a.a,b.a)||(a.a==b.a&&less(a.b,b.b));});
            // Certified CCW boundary chain: interior directed edges cancel in
            // mutually reversed pairs. Boundary is exactly one positive loop.
            // The winding number then forces interior multiplicity one almost
            // everywhere; checking area alone would miss an overlap + a hole.
            for(std::size_t i=0;i<inside.size();i+=2)
            {
                const auto a=inside[i];
                if(i+1==inside.size()||a.a!=inside[i+1].a||a.b!=inside[i+1].b||a.sign==inside[i+1].sign)
                    return Status::InvalidTiling;
                if(i+2<inside.size()&&a.a==inside[i+2].a&&a.b==inside[i+2].b)return Status::InvalidTiling;
            }
            std::sort(border.begin(),border.end(),[](Run a,Run b){return a.side<b.side||(a.side==b.side&&a.lo<b.lo);});
            std::size_t j=0;
            for(int side=0;side<4;++side)
            {
                int pos=side%2?r.lo.y:r.lo.x;
                for(;j<border.size()&&border[j].side==side;++j)
                {
                    if(border[j].lo!=pos)return Status::InvalidTiling;
                    pos=border[j].hi;
                }
                if(pos!=(side%2?r.hi.y:r.hi.x))return Status::InvalidTiling;
            }
            return Status::Ok;
        }
        inline bool inside(const Triangle& t,Point p) noexcept
        {return turn(t.xy[0],t.xy[1],p)>=0&&turn(t.xy[1],t.xy[2],p)>=0&&turn(t.xy[2],t.xy[0],p)>=0;}
        inline int hull(const Triangle& a,const Triangle& b,std::array<Point,30>& h)
        {
            std::array<Point,15> pts{};int n=0;
            for(auto p:a.xy)if(inside(b,p))pts[n++]=scaled(p);
            for(auto p:b.xy)if(inside(a,p))pts[n++]=scaled(p);
            for(int i=0;i<3;++i)for(int j=0;j<3;++j)
            {
                const Point p=a.xy[i],q=a.xy[(i+1)%3],r=b.xy[j],s=b.xy[(j+1)%3];
                const I t0=turn(p,q,r),t1=turn(p,q,s),t2=turn(r,s,p),t3=turn(r,s,q);
                // End-point and collinear intersections were included by the
                // containment pass. Strict crossings require opposite signs.
                if(!((t0<0&&t1>0)||(t1<0&&t0>0))||!((t2<0&&t3>0)||(t3<0&&t2>0)))continue;
                const Point u=primitive(p,q),v=primitive(r,s);
                const I den=cross(u,v),num=cross(sub(r,p),v);
                const I t=num*(Scale/den); // exact: den divides 60 by tiling precheck
                pts[n++]={int(Scale*p.x+t*u.x),int(Scale*p.y+t*u.y)};
            }
            if(n<3)return 0;
            std::sort(pts.begin(),pts.begin()+n,less);
            n=int(std::unique(pts.begin(),pts.begin()+n)-pts.begin());
            if(n<3)return 0;
            int k=0;
            for(int i=0;i<n;++i){while(k>=2&&turn(h[k-2],h[k-1],pts[i])<=0)--k;h[k++]=pts[i];}
            const int low=k;
            for(int i=n-2;i>=0;--i){while(k>low&&turn(h[k-2],h[k-1],pts[i])<=0)--k;h[k++]=pts[i];}
            return k-1;
        }
        inline Rect box(const Triangle& t)
        {
            Rect r{t.xy[0],t.xy[0]};
            for(auto p:t.xy)
            {
                r.lo.x=(std::min)(r.lo.x,p.x);r.hi.x=(std::max)(r.hi.x,p.x);
                r.lo.y=(std::min)(r.lo.y,p.y);r.hi.y=(std::max)(r.hi.y,p.y);
            }
            return r;
        }
    }
    [[nodiscard]] inline bool Barycentric(const Triangle& t,Point xy60,Weights& out) noexcept
    {
        using namespace Detail;
        if(!coord(xy60,MaxExtent*Scale))return false;
        for(auto p:t.xy)if(!coord(p))return false;
        const auto a=scaled(t.xy[0]),b=scaled(t.xy[1]),c=scaled(t.xy[2]);
        Weights w{{turn(b,c,xy60),turn(c,a,xy60),turn(a,b,xy60)},turn(a,b,c)};
        if(w.den<=0||w.num[0]<0||w.num[1]<0||w.num[2]<0)return false;
        out=w;return true;
    }
    // Transactional on every error. Limits bound comparison count and output
    // records as well as input cardinality; no fallback to an inexact overlay.
    [[nodiscard]] inline Status Build(std::span<const Triangle> oldMesh,std::span<const Triangle> newMesh,
                                      Rect domain,Overlay& out,Limits limits={})
    {
        using namespace Detail;
        if(oldMesh.empty()||newMesh.empty()||!coord(domain.lo)||!coord(domain.hi)||
           domain.lo.x>=domain.hi.x||domain.lo.y>=domain.hi.y)return Status::InvalidInput;
        if(oldMesh.size()>MaxTriangles||newMesh.size()>MaxTriangles||limits.maxPieces>MaxPieces||
           limits.maxPairChecks>MaxPairChecks||oldMesh.size()*newMesh.size()>limits.maxPairChecks)return Status::LimitExceeded;
        try
        {
            for(auto t:{oldMesh,newMesh}){const auto s=tiling(t,domain);if(s!=Status::Ok)return s;}
            const auto least=(std::max)(oldMesh.size(),newMesh.size());
            if(least>limits.maxPieces)return Status::LimitExceeded;
            Overlay next;next.pieces.reserve(least);
            std::vector<Rect> boxes;boxes.reserve(newMesh.size());for(auto& t:newMesh)boxes.push_back(box(t));
            I sum=0;
            for(unsigned i=0;i<oldMesh.size();++i)
            {
                const auto a=box(oldMesh[i]);
                for(unsigned j=0;j<newMesh.size();++j)
                {
                    const auto b=boxes[j];
                    if(a.lo.x>=b.hi.x||b.lo.x>=a.hi.x||a.lo.y>=b.hi.y||b.lo.y>=a.hi.y)continue;
                    std::array<Point,30> h;int n=hull(oldMesh[i],newMesh[j],h);
                    for(int k=1;k+1<n;++k)
                    {
                        if(next.pieces.size()==limits.maxPieces)return Status::LimitExceeded;
                        if(next.pieces.size()==next.pieces.capacity())
                            next.pieces.reserve((std::min)(std::size_t(limits.maxPieces),2*next.pieces.size()));
                        const I area=turn(h[0],h[k],h[k+1]);if(area<=0)return Status::InvalidTiling;
                        sum+=area;next.pieces.push_back({i,j,{h[0],h[k],h[k+1]}});
                    }
                }
            }
            if(sum!=2*I(domain.hi.x-domain.lo.x)*(domain.hi.y-domain.lo.y)*Scale*Scale)return Status::InvalidTiling;
            out=std::move(next);return Status::Ok;
        }
        catch(const std::bad_alloc&){return Status::LimitExceeded;}
        catch(const std::length_error&){return Status::LimitExceeded;}
    }

    struct FaceOverlay
    {
        int extent{};
        // Chart records use local face triangle order: add the corresponding
        // FaceRange::firstIndex to 3*localTriangle to find the engine indices.
        std::vector<Triangle> displayed,candidate;
        Overlay correspondence;
    };
    namespace Detail
    {
        inline bool faceKey(const PlanetNestedEarth::VertexKey& k,PlanetNestedEarth::Face face,
                            int& w,Point& uv) noexcept
        {
            for(auto x:k)if(x < -MaxExtent||x>MaxExtent)return false;
            using F=PlanetNestedEarth::Face;
            switch(face)
            {
                case F::PositiveX:w=k[0];uv={k[1],k[2]};break;
                case F::NegativeX:w=-k[0];uv={-k[1],k[2]};break;
                case F::PositiveY:w=k[1];uv={k[2],k[0]};break;
                case F::NegativeY:w=-k[1];uv={-k[2],k[0]};break;
                case F::PositiveZ:w=k[2];uv={k[0],k[1]};break;
                case F::NegativeZ:w=-k[2];uv={-k[0],k[1]};break;
                default:return false;
            }
            return w>0&&coord(uv,w);
        }
        inline Status extract(const PlanetNestedEarth::Result& src,PlanetNestedEarth::Face face,
                              int& extent,std::vector<Triangle>& result)
        {
            if(static_cast<unsigned>(face)>=src.faces.size()||src.mesh.vertices.size()!=src.vertexKeys.size())
                return Status::InvalidInput;
            const auto range=src.faces[static_cast<unsigned>(face)];
            if(range.indexCount>3*MaxTriangles)return Status::LimitExceeded;
            if(range.indexCount==0||range.indexCount%3||range.firstIndex%3||
               range.firstIndex>src.mesh.indices.size()||range.indexCount>src.mesh.indices.size()-range.firstIndex)
                return Status::InvalidInput;
            result.resize(range.indexCount/3);
            for(unsigned i=0;i<range.indexCount;++i)
            {
                const auto id=src.mesh.indices[std::size_t(range.firstIndex)+i];if(id>=src.vertexKeys.size())return Status::InvalidInput;
                int w;
                if(!faceKey(src.vertexKeys[id],face,w,result[i/3].xy[i%3])||(i&&extent!=w))return Status::InvalidInput;
                extent=w;
            }
            return Status::Ok;
        }
    }
    // Read exact key streams from actual nested-Earth results. Different base
    // lattice scales are lifted to their bounded LCM, NOT inferred from floats.
    [[nodiscard]] inline Status BuildFace(const PlanetNestedEarth::Result& oldMesh,
        const PlanetNestedEarth::Result& newMesh,PlanetNestedEarth::Face face,FaceOverlay& out,Limits limits={})
    {
        try
        {
            FaceOverlay next;int a=0,b=0;
            auto st=Detail::extract(oldMesh,face,a,next.displayed);if(st!=Status::Ok)return st;
            st=Detail::extract(newMesh,face,b,next.candidate);if(st!=Status::Ok)return st;
            const I common=I(a/std::gcd(a,b))*b;if(common>MaxExtent)return Status::LimitExceeded;
            next.extent=static_cast<int>(common);
            const auto lift=[&](std::vector<Triangle>& tris,int extent)
            {
                const auto scale=next.extent/extent;
                if(scale!=1)for(auto& t:tris)for(auto& p:t.xy){p.x*=scale;p.y*=scale;}
            };
            lift(next.displayed,a);lift(next.candidate,b);
            st=Build(next.displayed,next.candidate,{{-next.extent,-next.extent},{next.extent,next.extent}},
                     next.correspondence,limits);
            if(st!=Status::Ok)return st;
            out=std::move(next);return Status::Ok;
        }
        catch(const std::bad_alloc&){return Status::LimitExceeded;}
        catch(const std::length_error&){return Status::LimitExceeded;}
    }
}
