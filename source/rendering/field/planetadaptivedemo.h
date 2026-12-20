#pragma once

#include "fieldshapes.h"
#include "planetadaptivesurface.h"
#include "../../procedural/noise.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <utility>
#include <vector>

// Baked art-scale demonstration, not a whole planet, editable octree, or
// a streaming renderer. Only this small closed asteroid contains mixed LOD.
namespace UnifiedField::PlanetAdaptiveDemo
{
    inline constexpr char Name[] = "Asteroid Cave (Mixed LOD)";
    inline constexpr int CoarseSide = 16;
    inline constexpr int CoarseWidth = 2; // Finest lattice indices.
    inline constexpr double FinestSpacing = 0.125;
    inline constexpr int MinIndex = -CoarseSide;
    inline constexpr int MaxIndex = CoarseSide;
    inline constexpr std::size_t ExpandedVertexBytes = 12u * sizeof(float);
    inline constexpr std::size_t MaxExpandedBytes = 8u * 1024u * 1024u;
    inline constexpr std::uint32_t MaxTriangles =
        static_cast<std::uint32_t>(MaxExpandedBytes / (3u * ExpandedVertexBytes));

    struct CutStatistics
    {
        std::uint32_t coarseParents = 0;
        std::uint32_t refinedParents = 0;
        std::uint32_t transitionCells = 0;   // Includes edge-only neighbors of the fine region.
        std::uint32_t fineInterfaceFaces = 0;
    };

    namespace Detail
    {
        inline constexpr Vec3 Centre{0.05, -0.015, 0.08};
        inline constexpr Vec3 radii{1.54, 1.27, 1.38};
        inline constexpr Vec3 craterDirection{0.2770355487, 0.8865137560, 0.3704145410};
        inline constexpr Vec3 portalA{-1.98, 0.095, -0.43};
        inline constexpr Vec3 turn{-0.16, -0.11, 0.065};
        inline constexpr Vec3 portalB{1.98, 0.17, 0.51};

        inline double Smooth(double lo, double hi, double v) noexcept
        {
            const double t = std::clamp((v-lo)/(hi-lo),0.0,1.0);
            return t*t*(3.0-2.0*t);
        }

        inline Vec3 EllipsoidCoordinate(Vec3 p) noexcept
        {
            return {(p.x-Centre.x)/radii.x,(p.y-Centre.y)/radii.y,(p.z-Centre.z)/radii.z};
        }

        inline double CraterCosine(Vec3 unit) noexcept
        {
            return unit.x*craterDirection.x + unit.y*craterDirection.y + unit.z*craterDirection.z;
        }

        inline double CraterProfile(Vec3 unit) noexcept
        {
            const double d = std::sqrt((std::max)(0.0, 2.0*(1.0-CraterCosine(unit)))) / 0.40;
            if (d >= 1.23)
                return 0.0;
            const double basin = 1.0 - d*d;
            const double bowl = d < 1.0 ? -0.24*basin*basin : 0.0;
            const double rim = 0.062*Smooth(0.68,0.93,d)*(1.0-Smooth(0.93,1.23,d));
            return bowl + rim;
        }

        inline float Noise(Vec3 p, std::uint32_t seed, float frequency, int octaves,
                           ProcStudio::FractalType fractal) noexcept
        {
            ProcStudio::NoiseParams params;
            params.BasisType = ProcStudio::Basis::Perlin;
            params.Fractal = fractal;
            params.Seed = seed;
            params.Frequency = frequency;
            params.Octaves = octaves;
            params.Lacunarity = 2.05f;
            return ProcStudio::FractalNoise(params,static_cast<float>(p.x),static_cast<float>(p.y),
                                          static_cast<float>(p.z),false);
        }

        inline Sample Passages(Vec3 p) noexcept
        {
            const auto a = Shapes::Capsule(p,portalA,turn,0.30);
            const auto b = Shapes::Capsule(p,turn,portalB,0.25);
            return Shapes::SmoothUnion(a,b,0.15);
        }

        inline bool Refine(Vec3 p) noexcept
        {
            const auto q = EllipsoidCoordinate(p);
            const double r = std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z);
            const auto cave = Passages(p);
            // A conservative feature region, not a visibility-based LOD.
            // The test below includes enough halo for both portal rims and
            // the curved cavern wall even when the surface crosses a cell corner.
            const bool cavern = cave.IsValid() && cave.value < 0.26 && r < 1.19;
            const bool lunarBowl = r >= 0.61 && r < 1.18 &&
                CraterCosine({q.x/r,q.y/r,q.z/r}) > 0.75;
            return cavern || lunarBowl;
        }
    }

    inline double Evaluate(Vec3 p) noexcept
    {
        using namespace Detail;
        if (!UnifiedField::Detail::Finite(p))
            return std::numeric_limits<double>::quiet_NaN();
        const auto q = EllipsoidCoordinate(p);
        const double r = std::sqrt(q.x*q.x+q.y*q.y+q.z*q.z);
        double surface = 1.22*(r-1.0);
        if (r > 0.25)
        {
            const Vec3 d{q.x/r,q.y/r,q.z/r};
            const double low = static_cast<double>(Noise(d,913u,2.4f,3,ProcStudio::FractalType::FBm));
            const double ridge = static_cast<double>(Noise(d,1201u,7.1f,3,ProcStudio::FractalType::Ridged));
            const double relief = 0.155*(2.0*low-1.0) + 0.068*(2.0*ridge-1.0) + CraterProfile(d);
            surface -= Smooth(0.25,0.52,r)*relief;
        }
        const auto carved = Shapes::SmoothDifference(Sample::Implicit(surface),Passages(p),0.085);
        return carved.IsValid() ? carved.value : std::numeric_limits<double>::quiet_NaN();
    }

    inline PlanetAdaptiveSurface::Request Request() noexcept
    {
        return {{MinIndex,MinIndex,MinIndex},{MaxIndex,MaxIndex,MaxIndex},{},{FinestSpacing},FinestSpacing/128.0};
    }

    // Construct a complete dyadic cut. The split decision lives on the global
    // coarse edge: any one of the four incident refined parents requires it.
    // That includes edges whose coarse owner sees no fine face of its own.
    inline PlanetAdaptiveSurface::Status MakeCut(std::vector<PlanetTransition::Cell>& out, CutStatistics& stats)
    {
        using namespace PlanetAdaptiveSurface;
        using namespace PlanetTransition;
        constexpr std::size_t parents = CoarseSide*CoarseSide*CoarseSide;
        std::array<bool,parents> refined{};
        const auto offset = [](int x,int y,int z){return static_cast<std::size_t>((z*CoarseSide+y)*CoarseSide+x);};
        const auto origin = [](int n){return std::int64_t(MinIndex+CoarseWidth*n);};
        const auto fine = [&](const std::array<int,3>& child){
            for (int v : child)
                if (v < 0 || v >= CoarseSide)
                    return false;
            return refined[offset(child[0],child[1],child[2])];
        };

        std::vector<PlanetTransition::Cell> cells;
        CutStatistics computed{};
        computed.coarseParents = static_cast<std::uint32_t>(parents);
        for (int z=0;z!=CoarseSide;++z) for (int y=0;y!=CoarseSide;++y) for (int x=0;x!=CoarseSide;++x)
        {
            const auto atCenter = [&](int i){return static_cast<double>(origin(i)+1)*FinestSpacing;};
            const bool split = PlanetAdaptiveDemo::Detail::Refine({atCenter(x),atCenter(y),atCenter(z)});
            refined[offset(x,y,z)] = split;
            computed.refinedParents += split ? 1u : 0u;
        }
        const std::size_t leaves = parents+7u*computed.refinedParents;
        if (leaves > Limits{}.maxCells)
            return PlanetAdaptiveSurface::Status::LimitExceeded;

        try
        {
            cells.reserve(leaves);
            for (int z=0;z!=CoarseSide;++z) for (int y=0;y!=CoarseSide;++y) for (int x=0;x!=CoarseSide;++x)
            {
                const PlanetField::Index3 base{origin(x),origin(y),origin(z)};
                std::array<int,3> p{x,y,z};
                if (fine(p))
                {
                    for (int dz=0;dz!=2;++dz) for (int dy=0;dy!=2;++dy) for (int dx=0;dx!=2;++dx)
                        cells.push_back({{base.x+dx,base.y+dy,base.z+dz},{},0,0,0});
                    continue;
                }
                std::uint8_t faces = 0;
                std::uint16_t edges = 0;
                for (unsigned axis=0;axis!=3;++axis)
                {
                    for (unsigned side=0;side!=2;++side)
                    {
                        auto neighbor = p;
                        neighbor[axis] += side ? 1 : -1;
                        if (fine(neighbor))
                        {
                            faces |= FaceBit(axis,side);
                            ++computed.fineInterfaceFaces;
                        }
                    }
                    const unsigned uAxis=(axis+1u)%3u, vAxis=(axis+2u)%3u;
                    for (unsigned u=0;u!=2;++u) for (unsigned v=0;v!=2;++v)
                    {
                        bool split = false;
                        for (int du=-1;du<=0;++du) for (int dv=-1;dv<=0;++dv)
                        {
                            auto incident = p;
                            incident[uAxis] += du+static_cast<int>(u);
                            incident[vAxis] += dv+static_cast<int>(v);
                            split |= fine(incident);
                        }
                        if (split)
                            edges |= EdgeBit(axis,u,v);
                    }
                }
                computed.transitionCells += edges ? 1u : 0u;
                cells.push_back({base,{},1,faces,edges});
            }
        }
        catch (const std::bad_alloc&)
        {
            return PlanetAdaptiveSurface::Status::LimitExceeded;
        }
        out = std::move(cells);
        stats = computed;
        return PlanetAdaptiveSurface::Status::Ok;
    }

    inline PlanetAdaptiveSurface::Status Build(PlanetAdaptiveSurface::Result& out, CutStatistics* statistics=nullptr)
    {
        std::vector<PlanetTransition::Cell> cells;
        CutStatistics computed;
        const auto cut=MakeCut(cells,computed);
        if (cut!=PlanetAdaptiveSurface::Status::Ok)
            return cut;
        PlanetAdaptiveSurface::Limits limits;
        limits.maxTriangles=MaxTriangles;
        const auto status=PlanetAdaptiveSurface::Extract(Request(),cells.data(),cells.size(),Evaluate,out,limits);
        if (statistics && status==PlanetAdaptiveSurface::Status::Ok)
            *statistics=computed;
        return status;
    }
}
