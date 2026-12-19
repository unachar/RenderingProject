#pragma once

#include "fieldcore.h"

#include <array>

namespace UnifiedField::Gaussian4D
{
    // Joint Gaussian in (metres, seconds), in conditional/Schur form.
    // The three spatial sigmas describe X | T, not the marginal spatial
    // covariance. Velocity is Cov(X,T) / Var(T); it is not a frame simulation.
    struct Primitive
    {
        Vec3 center{}, velocity{}, spatialSigma{1,1,1}, color{};
        double meanTime=0.0, sigmaTime=1.0, extinction=0.0;
    };

    struct Slice
    {
        Vec3 center{}, spatialSigma{}, color{};
        double extinction=0.0, weight=0.0;
    };

    using Covariance4=std::array<std::array<double,4>,4>;

    [[nodiscard]] inline bool Valid(const Primitive& p) noexcept
    {
        if (!Detail::Finite(p.center) || !Detail::Finite(p.velocity) ||
            !Detail::Finite(p.spatialSigma) || !Detail::Finite(p.color) ||
            p.color.x<0 || p.color.y<0 || p.color.z<0 || !std::isfinite(p.meanTime) ||
            !(p.extinction>=0.0 && std::isfinite(p.extinction)))
            return false;
        const double minimum=std::sqrt((std::numeric_limits<double>::min)());
        const double maximum=std::sqrt((std::numeric_limits<double>::max)())*0.125;
        if (!(p.sigmaTime>=minimum && p.sigmaTime<=maximum))
            return false;
        const auto axis=[minimum,maximum,&p](double origin,double speed,double sigma)
        {
            if (!(sigma>=minimum && sigma<=maximum))
                return false;
            const double oneSigmaMotion=std::abs(speed)*p.sigmaTime;
            return oneSigmaMotion<=maximum &&
                   std::isfinite(std::abs(origin)+4.0*oneSigmaMotion);
        };
        return axis(p.center.x,p.velocity.x,p.spatialSigma.x) &&
               axis(p.center.y,p.velocity.y,p.spatialSigma.y) &&
               axis(p.center.z,p.velocity.z,p.spatialSigma.z);
    }

    // Expose the underlying, unwindowed joint covariance. The optional finite
    // temporal support used in Evaluate does not change this parameterization.
    [[nodiscard]] inline bool JointCovariance(const Primitive& p,Covariance4& out) noexcept
    {
        if (!Valid(p))
            return false;
        const double e[]{p.velocity.x*p.sigmaTime,p.velocity.y*p.sigmaTime,
                         p.velocity.z*p.sigmaTime,p.sigmaTime};
        const double sigma[]{p.spatialSigma.x,p.spatialSigma.y,p.spatialSigma.z};
        Covariance4 result{};
        for (unsigned i=0;i<4;++i)
            for (unsigned j=0;j<4;++j)
                result[i][j]=e[i]*e[j]+(i==j && i<3?sigma[i]*sigma[i]:0.);
        out=result;
        return true;
    }

    // Evaluate directly at the given time, allowing scrubbing and reverse
    // playback with no history. Smooth fade of the marginal from 3 to 4 sigma
    // allows bounded work without an opacity step when a primitive expires.
    // Successful inactive times produce a zero record. Invalid inputs leave out.
    [[nodiscard]] inline bool Evaluate(const Primitive& p,double time,Slice& out) noexcept
    {
        if (!std::isfinite(time) || !Valid(p))
            return false;
        const double dt=time-p.meanTime;
        const double z=std::abs(dt/p.sigmaTime);
        if (z>=4.0 || p.extinction==0.0)
        {
            out={};
            return true;
        }
        const double u=(std::max)(z-3.0,0.0), v=1.0-u;
        const double weight=std::exp(-0.5*z*z)*v*v*(1.0+2.0*u);
        const Vec3 center{std::fma(p.velocity.x,dt,p.center.x),
                          std::fma(p.velocity.y,dt,p.center.y),
                          std::fma(p.velocity.z,dt,p.center.z)};
        if (!Detail::Finite(center))
            return false;
        out={center,p.spatialSigma,p.color,p.extinction*weight,weight};
        return true;
    }
}
