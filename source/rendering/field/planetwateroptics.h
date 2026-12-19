#pragma once

#include "fieldcore.h"
#include "volumeoptics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

namespace UnifiedField::PlanetWaterOptics
{
    enum class Side : std::uint8_t { Air, Water };
    enum class Event : std::uint8_t { Refraction, TotalInternalReflection, GrazingReflection, IndexMatched };
    enum class Status : std::uint8_t { Ok, InvalidInput, OrientationIndeterminate, CriticalIndeterminate };

    struct Indices
    {
        double air=1.0;
        double water=1.333; // Existing representative water IOR (source/science/matter/scientificmaterial.cpp).
    };

    struct InterfaceQuery
    {
        Vec3 incident{0,-1,0}; // Direction of propagation toward the interface, not a direction toward the viewer.
        Vec3 airwardNormal{0,1,0}; // Surface normal always points from water to air.
        Side from=Side::Air;
        Indices indices{};
    };

    struct InterfaceResult
    {
        Vec3 reflected;
        Vec3 refracted; // Zero when no power crosses the interface.
        double reflectance=0;
        double transmittance=1;
        Event event=Event::Refraction;
    };

    struct WaterPath
    {
        double lengthMetres=0; // Actual length travelled in water, not vertical/scene depth.
        Vec3 absorptionPerMetre; // Homogeneous channel coefficients (R,G,B).
    };

    namespace Detail
    {
        [[nodiscard]] inline bool Unit(Vec3 v,Vec3& out) noexcept
        {
            if(!UnifiedField::Detail::Finite(v))
                return false;
            const double m=(std::max)({std::abs(v.x),std::abs(v.y),std::abs(v.z)});
            if(!(m>0.0))
                return false;
            const Vec3 scaled{v.x/m,v.y/m,v.z/m};
            const auto length=std::hypot(scaled.x,scaled.y,scaled.z);
            out={scaled.x/length,scaled.y/length,scaled.z/length};
            return true;
        }

        [[nodiscard]] inline double Dot(Vec3 a,Vec3 b) noexcept
        {
            return std::fma(a.x,b.x,std::fma(a.y,b.y,a.z*b.z));
        }

        [[nodiscard]] inline double DifferenceProduct(double a,double b,double c,double d) noexcept
        {
            // Compensate both product roundings. In particular cross(v,v)
            // should be exactly zero, not a tiny false oblique direction.
            const auto cd=c*d;
            return std::fma(a,b,-cd)+std::fma(-c,d,cd);
        }

        [[nodiscard]] inline Vec3 Cross(Vec3 a,Vec3 b) noexcept
        {
            return {DifferenceProduct(a.y,b.z,a.z,b.y),DifferenceProduct(a.z,b.x,a.x,b.z),
                    DifferenceProduct(a.x,b.y,a.y,b.x)};
        }

        [[nodiscard]] inline Vec3 AddScaled(Vec3 a,Vec3 b,double scale) noexcept
        {
            return {std::fma(scale,b.x,a.x),std::fma(scale,b.y,a.y),std::fma(scale,b.z,a.z)};
        }

        [[nodiscard]] inline bool Ior(double n) noexcept
        {
            // Bounded reference for ordinary real, nonmagnetic optical media,
            // not complex metallic IOR, dispersion or exotic negative index.
            return n>=1.0 && n<=4.0;
        }

        struct Power {double r,t;};

        [[nodiscard]] inline Power Polarized(double a,double b) noexcept
        {
            const double sum=a+b;
            const double amplitude=(a-b)/sum;
            // Use the positive flux expression (equivalent to 1-R) so a
            // grazing transmitted fraction isn't rounded away by subtraction.
            return {amplitude*amplitude,4.0*(a/sum)*(b/sum)};
        }
    }

    // Single lossless interface, unpolarized incident light. R and T are power
    // fractions at the boundary, NOT a BSDF or a radiance étendue conversion.
    // The incoming side is explicit: never silently flip an authored side.
    // A binary64 ambiguity at the critical angle is not certified TIR.
    // Non-Ok leaves out unchanged. No ray traversal or scene dependence.
    [[nodiscard]] inline Status EvaluateInterface(const InterfaceQuery& q,InterfaceResult& out) noexcept
    {
        Vec3 incident,normal;
        if((q.from!=Side::Air && q.from!=Side::Water) || !Detail::Ior(q.indices.air) ||
           !Detail::Ior(q.indices.water) || !Detail::Unit(q.incident,incident) || !Detail::Unit(q.airwardNormal,normal))
            return Status::InvalidInput;
        const bool airborne=q.from==Side::Air;
        const double ni=airborne?q.indices.air:q.indices.water;
        const double nt=airborne?q.indices.water:q.indices.air;
        if(!airborne)
            normal={-normal.x,-normal.y,-normal.z};

        // Orientation is measured after normalization to bound all roundoff.
        // A tiny backwards projection is ambiguous, not an invitation to
        // silently flip the medium or pretend the input was exactly grazing.
        constexpr double guard=8.0*std::numeric_limits<double>::epsilon();
        const double measuredCos=-Detail::Dot(incident,normal);
        if(measuredCos<0.0)
            return measuredCos < -guard ? Status::InvalidInput : Status::OrientationIndeterminate;
        const double cosI=(std::min)(1.0,measuredCos);
        InterfaceResult result;
        if(!Detail::Unit(Detail::AddScaled(incident,normal,2.0*cosI),result.reflected))
            return Status::InvalidInput;
        if(ni==nt)
        {
            result.refracted=incident;
            result.event=Event::IndexMatched;
            out=result;
            return Status::Ok;
        }

        const Vec3 binormal=Detail::Cross(incident,normal);
        const double sinI=(std::min)(1.0,std::hypot(binormal.x,binormal.y,binormal.z));
        const double eta=ni/nt;
        const double sinT=eta*sinI;
        if(ni>nt && sinT>=1.0-guard)
        {
            if(sinT<=1.0+guard)
                return Status::CriticalIndeterminate;
            result.reflectance=1.0;
            result.transmittance=0.0;
            result.event=Event::TotalInternalReflection;
            out=result;
            return Status::Ok;
        }
        if(cosI==0.0)
        {
            result.reflectance=1.0;
            result.transmittance=0.0;
            result.event=Event::GrazingReflection;
            out=result;
            return Status::Ok;
        }

        const double cosT=std::sqrt(std::fma(-sinT,sinT,1.0));
        const Vec3 tangent=Detail::Cross(normal,binormal);
        if(!Detail::Unit(Detail::AddScaled({eta*tangent.x,eta*tangent.y,eta*tangent.z},normal,-cosT),
                         result.refracted))
            return Status::InvalidInput;
        const auto s=Detail::Polarized(ni*cosI,nt*cosT);
        const auto p=Detail::Polarized(nt*cosI,ni*cosT);
        result.reflectance=(s.r+p.r)*0.5;
        result.transmittance=(std::min)(1.0,(s.t+p.t)*0.5); // Only discard positive arithmetic roundoff above one.
        out=result;
        return Status::Ok;
    }

    // Independent homogeneous water segment. Reuses the existing volume
    // attenuation implementation; no tint-derived absorption or thickness.
    // Apply it to either ray if and where that ray actually travels in water.
    // Zero-length or vacuum transmission is exactly one; optically thick
    // finite inputs may underflow to zero without being invalid. No in-scatter.
    [[nodiscard]] inline Status EvaluateWaterPath(const WaterPath& q,Vec3& out) noexcept
    {
        const std::array<double,3> sigma{q.absorptionPerMetre.x,q.absorptionPerMetre.y,q.absorptionPerMetre.z};
        std::array<double,3> trans{};
        for(std::size_t i=0;i<sigma.size();++i)
        {
            VolumeOptics::Segment segment;
            segment.lengthMetres=q.lengthMetres;
            segment.absorptionPerMetre=sigma[i];
            VolumeOptics::Result attenuation;
            if(VolumeOptics::Integrate(&segment,1,0.0,attenuation)!=VolumeOptics::Status::Ok)
                return Status::InvalidInput;
            trans[i]=attenuation.transmittance;
        }
        out={trans[0],trans[1],trans[2]};
        return Status::Ok;
    }
}
