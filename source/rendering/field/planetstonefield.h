#pragma once

#include "planetfield.h"
#include <array>

namespace UnifiedField::PlanetStoneField
{
    inline constexpr unsigned MaxStones=16;

    struct Options
    {
        Vec3 anchorDirection{0,1,0};     // Fixed planet-local direction, not the camera.
        std::uint32_t seed=1;
        unsigned count=8;
        double spanMetres=8;             // Width of the tangent square containing stone anchors.
        double minRadiusMetres=.12, maxRadiusMetres=.55;
        std::uint32_t material=0x0085878bu;
    };

    struct Stone
    {
        Vec3 center, up, tangent, bitangent;
        Vec3 axes;                       // Tangent, radial, bitangent half axes, in metres.
        std::uint32_t material=0;
    };

    enum class Status {Ok, InvalidInput, BudgetExceeded};

    class Catalogue
    {
        unsigned count_=0;
        std::array<Stone,MaxStones> stones_{};
        template<class Height> friend Status Build(const PlanetField::Planet&,const Options&,Height&&,Catalogue&);
    public:
        unsigned Count() const noexcept {return count_;}
        const Stone* At(unsigned index) const noexcept {return index<count_?&stones_[index]:nullptr;}
    };

    namespace Detail
    {
        inline double Dot(Vec3 a,Vec3 b) noexcept {return a.x*b.x+a.y*b.y+a.z*b.z;}
        inline Vec3 Cross(Vec3 a,Vec3 b) noexcept {return {a.y*b.z-a.z*b.y,a.z*b.x-a.x*b.z,a.x*b.y-a.y*b.x};}
        inline bool Unit(Vec3 a,Vec3& b) noexcept
        {
            if(!UnifiedField::Detail::Finite(a)) return false;
            const double scale=(std::max)({std::abs(a.x),std::abs(a.y),std::abs(a.z)});
            if(!(scale>0)) return false;
            a={a.x/scale,a.y/scale,a.z/scale};
            const double l=std::hypot(a.x,a.y,a.z);
            b={a.x/l,a.y/l,a.z/l};
            return true;
        }
        inline Vec3 Scale(Vec3 a,double f) noexcept {return {a.x*f,a.y*f,a.z*f};}
        inline Vec3 Add(Vec3 a,Vec3 b) noexcept {return {a.x+b.x,a.y+b.y,a.z+b.z};}
        // After every mix the result is reduced to 24 exact fraction bits. Each
        // stone/parameter uses its own index; increasing the count keeps old stones.
        inline double UnitHash(std::uint32_t seed,unsigned stone,unsigned lane) noexcept
        {
            std::uint32_t x=seed+0x9e3779b9u*(1u+stone)+0x85ebca6bu*(1u+lane);
            x^=x>>16; x*=0x21f0aaadu; x^=x>>15; x*=0x735a2d97u; x^=x>>15;
            return double(x>>8)*0x1p-24;
        }
    }

    // Build a finite hand-placed patch. At most one actual elevation evaluation
    // per stone. Seeding uses the explicit patch seed; elevation uses planet.seed.
    template<class Height>
    [[nodiscard]] Status Build(const PlanetField::Planet& planet,const Options& o,Height&& elevation,Catalogue& out)
    {
        if(o.count>MaxStones) return Status::BudgetExceeded;
        if(!UnifiedField::Detail::PositiveLength(planet.radius) ||
           !(planet.maxDisplacement>=0 && planet.maxDisplacement<planet.radius) ||
           !UnifiedField::Detail::PositiveLength(o.spanMetres) ||
           !UnifiedField::Detail::PositiveLength(o.minRadiusMetres) ||
           !(o.maxRadiusMetres>=o.minRadiusMetres && o.maxRadiusMetres<=planet.radius*.025) ||
           o.spanMetres>planet.radius*.1) return Status::InvalidInput;
        const double outer=planet.radius+planet.maxDisplacement+2*o.maxRadiusMetres;
        // Tangent metre offsets and rock heights must be resolvable at planet scale.
        if(!std::isfinite(outer) || std::nextafter(outer,std::numeric_limits<double>::infinity())-outer>
              (std::min)(o.spanMetres,o.minRadiusMetres)/256) return Status::InvalidInput;
        Vec3 up{}, side{};
        if(!Detail::Unit(o.anchorDirection,up)) return Status::InvalidInput;
        const Vec3 pole=std::abs(up.y)<.8 ? Vec3{0,1,0} : Vec3{1,0,0};
        if(!Detail::Unit(Detail::Cross(pole,up),side)) return Status::InvalidInput;
        const Vec3 across=Detail::Cross(up,side);
        Catalogue pending;
        for(unsigned i=0;i<o.count;++i)
        {
            const auto u=[&](unsigned j){return Detail::UnitHash(o.seed,i,j);};
            Vec3 radial{}, a{};
            const Vec3 d=Detail::Add(Detail::Scale(up,planet.radius),
                Detail::Add(Detail::Scale(side,(u(0)-.5)*o.spanMetres),Detail::Scale(across,(u(1)-.5)*o.spanMetres)));
            if(!Detail::Unit(d,radial) || !Detail::Unit(Detail::Cross(pole,radial),a)) return Status::InvalidInput;
            const auto height=elevation(radial,planet.seed);
            if(!std::isfinite(height.height) || std::abs(height.height)>planet.maxDisplacement) return Status::InvalidInput;
            const Vec3 b=Detail::Cross(radial,a);
            const double angle=u(2)*6.2831853071795864769;
            const Vec3 t=Detail::Add(Detail::Scale(a,std::cos(angle)),Detail::Scale(b,std::sin(angle)));
            const double r=std::lerp(o.minRadiusMetres,o.maxRadiusMetres,u(3));
            const Vec3 axes{r,r*(.4+.48*u(4)),r*(.57+.39*u(5))};
            const double anchor=(planet.radius+height.height)-axes.y*(.08+.12*u(6));
            if(!UnifiedField::Detail::PositiveLength(anchor)) return Status::InvalidInput;
            pending.stones_[i]={Detail::Scale(radial,anchor),radial,t,Detail::Cross(radial,t),axes,o.material};
        }
        pending.count_=o.count;
        out=pending;
        return Status::Ok;
    }

    // Negative-inside union. A compact, smooth outer shell restores the input's
    // scalar value outside each rock without altering its zero set. No-distance
    // quality: neither a radial terrain residual nor this faceted ellipsoid is
    // a certified Euclidean marching step. Ties retain the underlying material.
    [[nodiscard]] inline Sample SampleAt(const Catalogue& patch,Vec3 p,Sample ground) noexcept
    {
        if(!ground.IsValid() || ground.kind!=FieldKind::SignedSurface || !UnifiedField::Detail::Finite(p)) return {};
        if(!patch.Count()) return ground;
        Sample best=Sample::Implicit(ground.value,ground.material);
        for(unsigned i=0;i<patch.Count();++i)
        {
            const auto& s=*patch.At(i);
            const Vec3 d=UnifiedField::Detail::Relative(p,s.center);
            const double r=s.axes.x, distance=std::hypot(d.x,d.y,d.z);
            if(distance>=2*r) continue;
            const double x=Detail::Dot(d,s.tangent)/r,y=Detail::Dot(d,s.up)/s.axes.y,z=Detail::Dot(d,s.bitangent)/s.axes.z;
            const double shape=(std::max)({std::hypot(x,y,z)-1.,.48*x+.86*y-.80,-.63*x+.46*y+.61*z-.83});
            const double rock=shape*(std::min)({s.axes.x,s.axes.y,s.axes.z});
            // Full weight anywhere the rock can be inside; both candidate
            // fields are nonnegative outside the union, including in the fade.
            const double t=std::clamp(distance/r-1.,0.,1.);
            const double candidate=std::lerp(rock,ground.value,t*t*(3.-2.*t));
            if(candidate<best.value) best=Sample::Implicit(candidate,s.material);
        }
        return best;
    }
}
