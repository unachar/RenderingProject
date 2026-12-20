#pragma once

#include "planetfield.h"
#include "planetfieldsplat.h"

namespace UnifiedField::PlanetSplatWindow
{
    inline constexpr unsigned BrickCount=27;
    inline constexpr int MinExponent=-20, MaxExponent=20;
    inline constexpr std::int64_t MaxCoordinate=(std::int64_t{1}<<41)-1;
    inline constexpr unsigned PerBrickBudget=1024;
    static_assert(BrickCount*PerBrickBudget<=65536);

    struct Key
    {
        std::int64_t x=0, y=0, z=0;
        int exponent=0;
        bool operator==(const Key&) const = default;
    };
    struct Window
    {
        Key center;
        std::array<Key,BrickCount> keys{};
    };
    struct Retained
    {
        unsigned oldIndex=0,newIndex=0;
    };
    struct Change
    {
        std::array<Retained,BrickCount> retain{};
        std::array<unsigned,BrickCount> add{},remove{};
        unsigned retainCount=0,addCount=0,removeCount=0;
    };

    namespace Detail
    {
        inline bool Valid(Key k, std::int64_t limit) noexcept
        {
            return k.exponent>=MinExponent && k.exponent<=MaxExponent &&
                   k.x>=-limit && k.x<=limit && k.y>=-limit && k.y<=limit && k.z>=-limit && k.z<=limit;
        }
        inline Window Canonical(Key center) noexcept
        {
            Window w{};
            w.center=center;
            unsigned i=0;
            for (int z=-1;z<=1;++z)
                for (int y=-1;y<=1;++y)
                    for (int x=-1;x<=1;++x)
                        w.keys[i++]={center.x+x,center.y+y,center.z+z,center.exponent};
            return w;
        }
    }

    // A fixed-scale neighborhood only: focus changes request a new cohort, not
    // a camera-dependent field. Keep old draw data until any replacements are
    // fully baked/submitted. Exponent changes intentionally retain no old keys.
    [[nodiscard]] inline bool Build(Vec3 focus,int exponent,Window& out) noexcept
    {
        if (exponent<MinExponent || exponent>MaxExponent || !UnifiedField::Detail::Finite(focus))
            return false;
        constexpr auto limit=MaxCoordinate-1;
        const double width=std::ldexp(double(PlanetFieldSplat::MaxCells),exponent);
        const auto cell=[width](double p,std::int64_t& i)
        {
            const double q=p/width;
            const double floored=q==0.0 && p<0.0 ? -1.0 : std::floor(q);
            if (floored< -double(limit) || floored>double(limit))
                return false;
            i=static_cast<std::int64_t>(floored);
            return true;
        };
        Key k{0,0,0,exponent};
        if (!cell(focus.x,k.x) || !cell(focus.y,k.y) || !cell(focus.z,k.z))
            return false;
        out=Detail::Canonical(k);
        return true;
    }

    [[nodiscard]] inline bool Brick(Key key,PlanetFieldSplat::Options& out) noexcept
    {
        if (!Detail::Valid(key,MaxCoordinate))
            return false;
        const double step=std::ldexp(1.0,key.exponent);
        PlanetField::Index3 index;
        if (!PlanetField::Lattice::ChunkIndex({key.x,key.y,key.z},PlanetFieldSplat::MaxCells,{},0,index))
            return false;
        Vec3 origin;
        if (!PlanetField::Lattice{step}.Position(index,origin))
            return false;
        out={origin,step,PlanetFieldSplat::MaxCells,PerBrickBudget};
        return true;
    }

    [[nodiscard]] inline bool Delta(const Window& oldWindow,const Window& newWindow,Change& out) noexcept
    {
        if (!Detail::Valid(oldWindow.center,MaxCoordinate-1) ||
            !Detail::Valid(newWindow.center,MaxCoordinate-1) ||
            Detail::Canonical(oldWindow.center).keys!=oldWindow.keys ||
            Detail::Canonical(newWindow.center).keys!=newWindow.keys)
            return false;
        Change change{};
        std::array<bool,BrickCount> kept{};
        for (unsigned n=0;n<BrickCount;++n)
        {
            unsigned o=0;
            while(o<BrickCount && oldWindow.keys[o]!=newWindow.keys[n]) ++o;
            if (o<BrickCount)
            {
                kept[o]=true;
                change.retain[change.retainCount++]={o,n};
            }
            else
                change.add[change.addCount++]=n;
        }
        for (unsigned o=0;o<BrickCount;++o)
            if (!kept[o])
                change.remove[change.removeCount++]=o;
        out=change;
        return true;
    }
}
