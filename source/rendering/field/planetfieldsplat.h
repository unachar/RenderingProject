#pragma once

#include "fieldcore.h"

#include <array>
#include <limits>
#include <vector>

namespace UnifiedField::PlanetFieldSplat
{
    inline constexpr unsigned MaxCells = 16;
    inline constexpr unsigned MaxSplats = MaxCells * MaxCells * MaxCells;

    struct Options
    {
        Vec3 origin;                 // Min corner in the same FP64 space as the field.
        double cellSize = 1.0;
        unsigned cells = MaxCells;
        unsigned maxSplats = MaxSplats;
    };

    struct Splat
    {
        Vec3 center;                 // Subtract view origin in double before any float conversion.
        Vec3 normal;                 // Positive-outside, unit length.
        double radius = 0.0;         // Tangent support, not a guarantee of watertight coverage.
        std::uint32_t material = 0;
    };

    enum class Status { Ok, InvalidInput, BudgetExceeded };

    namespace Detail
    {
        inline Vec3 Mix(Vec3 a, Vec3 b, double t)
        {
            return {std::lerp(a.x,b.x,t),std::lerp(a.y,b.y,t),std::lerp(a.z,b.z,t)};
        }

        inline bool Valid(Sample v)
        {
            return v.kind == FieldKind::SignedSurface && v.IsValid();
        }

        template<class Evaluate>
        bool Gradient(Evaluate& field, Vec3 p, double h, Vec3& normal)
        {
            // A nominal half-ULP step can round back to an even coordinate.
            const auto tap=[](double center,double offset)
            {
                const double candidate=center+offset;
                return candidate!=center ? candidate : std::nextafter(center,
                    std::copysign(std::numeric_limits<double>::infinity(),offset));
            };
            const std::array<Vec3, 3> lo{{{tap(p.x,-h),p.y,p.z},{p.x,tap(p.y,-h),p.z},{p.x,p.y,tap(p.z,-h)}}};
            const std::array<Vec3, 3> hi{{{tap(p.x,h),p.y,p.z},{p.x,tap(p.y,h),p.z},{p.x,p.y,tap(p.z,h)}}};
            const double widths[]{hi[0].x-lo[0].x,hi[1].y-lo[1].y,hi[2].z-lo[2].z};
            double g[3]{};
            for (unsigned axis=0; axis<3; ++axis)
            {
                if (!(widths[axis]>0.0) || !UnifiedField::Detail::Finite(lo[axis]) ||
                    !UnifiedField::Detail::Finite(hi[axis]))
                    return false;
                const Sample a=field(lo[axis]), b=field(hi[axis]);
                if (!Valid(a) || !Valid(b))
                    return false;
                g[axis]=(b.value-a.value)/widths[axis];
            }
            normal={g[0],g[1],g[2]};
            return UnifiedField::Detail::Finite(normal);
        }

        inline constexpr std::array<std::array<unsigned,2>,12> Edges{{
            {0,1},{2,3},{4,5},{6,7},{0,2},{1,3},{4,6},{5,7},{0,4},{1,5},{2,6},{3,7}
        }};
    }

    // One representative per sign-crossing cell of a continuous signed surface.
    // The callable must also be defined just outside the brick (gradient taps).
    // Corner signs can miss tangent or sub-cell enclosed surfaces. No culling or
    // storage decisions should use this sampler as a certified occupancy query.
    // On non-Ok the previous result survives intact, including budget exhaustion.
    template<class Evaluate>
    [[nodiscard]] Status Build(const Options& options, Evaluate&& field, std::vector<Splat>& output)
    {
        const unsigned n=options.cells, side=n+1;
        const double step=options.cellSize;
        if (n==0 || n>MaxCells || options.maxSplats>MaxSplats ||
            !UnifiedField::Detail::PositiveLength(step) || !UnifiedField::Detail::Finite(options.origin))
            return Status::InvalidInput;

        std::array<Vec3,MaxCells+1> axes{};
        for (unsigned i=0;i<side;++i)
        {
            const auto o=options.origin;
            axes[i]={std::fma(step,i,o.x),std::fma(step,i,o.y),std::fma(step,i,o.z)};
            if (!UnifiedField::Detail::Finite(axes[i]))
                return Status::InvalidInput;
            if (i)
            {
                const auto p=axes[i-1];
                // Reject cells that have fewer than 64 representable divisions for refinement.
                if (axes[i].x-p.x<step*0.5 || axes[i].y-p.y<step*0.5 || axes[i].z-p.z<step*0.5 ||
                    std::nextafter(p.x,axes[i].x)-p.x>step/64 ||
                    std::nextafter(p.y,axes[i].y)-p.y>step/64 ||
                    std::nextafter(p.z,axes[i].z)-p.z>step/64)
                    return Status::InvalidInput;
            }
        }
        const auto point=[&](unsigned x,unsigned y,unsigned z){return Vec3{axes[x].x,axes[y].y,axes[z].z};};
        const auto index=[side](unsigned x,unsigned y,unsigned z){return x+side*(y+side*z);};
        std::vector<double> values(side*side*side);
        for (unsigned z=0;z<side;++z)
            for (unsigned y=0;y<side;++y)
                for (unsigned x=0;x<side;++x)
                {
                    const Sample sample=field(point(x,y,z));
                    if (!Detail::Valid(sample))
                        return Status::InvalidInput;
                    values[index(x,y,z)]=sample.value;
                }

        std::vector<Splat> result;
        result.reserve((std::min)(options.maxSplats,n*n));
        for (unsigned z=0;z<n;++z)
            for (unsigned y=0;y<n;++y)
                for (unsigned x=0;x<n;++x)
                {
                    double v[8];
                    unsigned negative=0;
                    for (unsigned c=0;c<8;++c)
                    {
                        v[c]=values[index(x+(c&1u),y+((c>>1)&1u),z+(c>>2))];
                        negative+=v[c]<0.0;
                    }
                    if (negative==0 || negative==8)
                        continue;
                    if (result.size()>=options.maxSplats)
                        return Status::BudgetExceeded;
                    const Vec3 lo=point(x,y,z), hi=point(x+1,y+1,z+1);
                    const auto corner=[&](unsigned c){return point(x+(c&1u),y+((c>>1)&1u),z+(c>>2));};
                    unsigned count=0, first=0, second=0;
                    Vec3 mean{};
                    for (const auto edge:Detail::Edges)
                    {
                        const unsigned a=edge[0], b=edge[1];
                        if ((v[a]<0.0)==(v[b]<0.0))
                            continue;
                        if (count==0)
                        {
                            first=v[a]<0.0?a:b;
                            second=v[a]<0.0?b:a;
                        }
                        const double scale=(std::max)(std::abs(v[a]),std::abs(v[b]));
                        const double p=std::abs(v[a])/scale, q=std::abs(v[b])/scale, t=p/(p+q);
                        mean.x+=std::lerp(double(a&1u),double(b&1u),t);
                        mean.y+=std::lerp(double((a>>1)&1u),double((b>>1)&1u),t);
                        mean.z+=std::lerp(double(a>>2),double(b>>2),t);
                        ++count;
                    }
                    Vec3 p{std::lerp(lo.x,hi.x,mean.x/count),std::lerp(lo.y,hi.y,mean.y/count),
                           std::lerp(lo.z,hi.z,mean.z/count)};
                    Sample at=field(p);
                    if (!Detail::Valid(at))
                        return Status::InvalidInput;
                    Vec3 normal{};
                    bool projected=false;
                    const double gradStep=step/128.0;
                    for (unsigned i=0;i<=4;++i)
                    {
                        Vec3 g{};
                        if (!Detail::Gradient(field,p,gradStep,g))
                            break;
                        const double norm=std::hypot(g.x,g.y,g.z);
                        if (!UnifiedField::Detail::PositiveLength(norm))
                            break;
                        const double d=at.value/norm;
                        normal={g.x/norm,g.y/norm,g.z/norm};
                        if (std::abs(d)<=step*1.e-7)
                        {
                            // f/|grad f| is just a search heuristic for an
                            // implicit field. Verify a nearby zero by signs before
                            // accepting (e.g. a steep positive multiplier can
                            // make that quotient tiny far from the actual surface).
                            if (at.value==0.0)
                            {
                                projected=true;
                                break;
                            }
                            for (double direction : {-1.0, 1.0})
                            {
                                const double t=direction*step*4.e-7;
                                const Vec3 q{std::clamp(std::fma(normal.x,t,p.x),lo.x,hi.x),
                                             std::clamp(std::fma(normal.y,t,p.y),lo.y,hi.y),
                                             std::clamp(std::fma(normal.z,t,p.z),lo.z,hi.z)};
                                const Sample s=field(q);
                                if (!Detail::Valid(s))
                                    return Status::InvalidInput;
                                if (s.value==0.0 || (s.value<0.0)!=(at.value<0.0))
                                {
                                    projected=true;
                                    break;
                                }
                            }
                            break;
                        }
                        if (i==4 || !std::isfinite(d))
                            break;
                        const double delta=std::clamp(d,-step,step);
                        const Vec3 next{std::clamp(p.x-normal.x*delta,lo.x,hi.x),
                                        std::clamp(p.y-normal.y*delta,lo.y,hi.y),
                                        std::clamp(p.z-normal.z*delta,lo.z,hi.z)};
                        const Sample s=field(next);
                        if (!Detail::Valid(s))
                            return Status::InvalidInput;
                        if (std::abs(s.value)>=std::abs(at.value))
                            break;
                        p=next;
                        at=s;
                    }
                    if (!projected)
                    {
                        // Projection can stall at a boundary or at a saddle. An actual
                        // sign-changing edge is a bounded fallback for a continuous field.
                        Vec3 a=corner(first), b=corner(second);
                        double fa=v[first], fb=v[second];
                        for (unsigned i=0;i<26 && fb!=0.0;++i)
                        {
                            const Vec3 mid=Detail::Mix(a,b,0.5);
                            const Sample s=field(mid);
                            if (!Detail::Valid(s))
                                return Status::InvalidInput;
                            if (s.value<0.0) { a=mid; fa=s.value; }
                            else { b=mid; fb=s.value; }
                        }
                        p=std::abs(fa)<std::abs(fb)?a:b;
                        at=field(p);
                        Vec3 g{};
                        if (!Detail::Valid(at) || !Detail::Gradient(field,p,gradStep,g))
                            return Status::InvalidInput;
                        const double norm=std::hypot(g.x,g.y,g.z);
                        if (!UnifiedField::Detail::PositiveLength(norm))
                            return Status::InvalidInput;
                        normal={g.x/norm,g.y/norm,g.z/norm};
                    }
                    result.push_back({p,normal,step*0.86602540378443865,at.material});
                }
        output.swap(result);
        return Status::Ok;
    }
}
