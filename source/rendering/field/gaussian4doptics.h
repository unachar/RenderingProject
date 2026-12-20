#pragma once

#include "gaussian4d.h"

namespace UnifiedField::Gaussian4DOptics
{
    struct Result
    {
        double tau=0.0, transmittance=1.0;
    };

    namespace Internal
    {
        inline double Dot(Vec3 a,Vec3 b) noexcept
        {
            return std::fma(a.x,b.x,std::fma(a.y,b.y,a.z*b.z));
        }

        // Compensate a*b - c*d, important near an axial ray.
        inline double Det(double a,double b,double c,double d) noexcept
        {
            const double cd=c*d;
            return std::fma(a,b,-cd)+std::fma(-c,d,cd);
        }

        // log(erfc(x / sqrt(2))), x >= 0. The asymptotic expansion avoids
        // erfc underflow for a very faint tail with a very high central extinction.
        inline double LogTail(double x) noexcept
        {
            constexpr double invSqrtTwo=0.7071067811865475244;
            if (x<24.0)
                return std::log(std::erfc(x*invSqrtTwo));
            if (x>=72.0)
                return -std::numeric_limits<double>::infinity();
            const double inv=1.0/(x*x);
            double term=1.0, sum=1.0;
            for (int i=1;i<=10;++i)
            {
                term*=-double(2*i-1)*inv;
                sum+=term;
            }
            constexpr double logSqrtTwoOverPi=-0.22579135264472743236;
            return -.5*x*x-std::log(x)+logSqrtTwoOverPi+std::log(sum);
        }

        inline bool Neutral(Result& out) noexcept
        {
            out={0.0,1.0};
            return true;
        }
    }

    // Optical depth of ONE time-sliced anisotropic Gaussian, integrated from
    // eye+tNear*unitRay to eye+tFar*unitRay. tNear/tFar are metres, not device
    // depth. An opaque surface is handled by clipping tFar to its ray distance.
    // slice.extinction already includes the temporal weight; do not apply it twice.
    // Does not composite overlapping colored emission or infer opaque terrain.
    // On invalid/unrepresentable input, returns false without changing out.
    [[nodiscard]] inline bool Integrate(const Gaussian4D::Slice& s,const Vec3& eye,
        const Vec3& unitRay,double tNear,double tFar,Result& out) noexcept
    {
        using namespace Internal;
        if (!Detail::Finite(eye) || !Detail::Finite(unitRay) || !Detail::Finite(s.center) ||
            !Detail::Finite(s.spatialSigma) || !Detail::Finite(s.color) ||
            s.color.x<0.0 || s.color.y<0.0 || s.color.z<0.0 ||
            !(s.extinction>=0.0 && std::isfinite(s.extinction) && s.weight>=0.0 && s.weight<=1.0) ||
            !(tNear>=0.0 && tFar>=tNear && std::isfinite(tFar)))
            return false;
        const double norm=std::hypot(unitRay.x,unitRay.y,unitRay.z);
        if (!(std::abs(norm-1.0)<=1.e-10))
            return false;
        const Vec3 sigma=s.spatialSigma;
        if (!(sigma.x>0.0 && sigma.y>0.0 && sigma.z>0.0))
        {
            // Gaussian4D::Evaluate returns a zero record outside temporal support.
            if (sigma.x==0 && sigma.y==0 && sigma.z==0 && s.extinction==0 && s.weight==0)
                return Neutral(out);
            return false;
        }
        if (s.extinction==0.0 || tNear==tFar)
            return Neutral(out);
        const Vec3 d{unitRay.x/norm,unitRay.y/norm,unitRay.z/norm};
        const Vec3 v{d.x/sigma.x,d.y/sigma.y,d.z/sigma.z};
        if (!Detail::Finite(v))
            return false;
        const double speed=std::hypot(v.x,v.y,v.z); // reciprocal axial sigma (1/metre)
        if (!(speed>0.0 && std::isfinite(speed)))
            return false;
        const Vec3 h{v.x/speed,v.y/speed,v.z/speed};
        const Vec3 delta{eye.x-s.center.x,eye.y-s.center.y,eye.z-s.center.z};
        const auto at=[&](double t) {
            return Vec3{std::fma(d.x,t,delta.x)/sigma.x,std::fma(d.y,t,delta.y)/sigma.y,
                std::fma(d.z,t,delta.z)/sigma.z};
        };
        const Vec3 start=at(tNear), finish=at(tFar);
        if (!Detail::Finite(start) || !Detail::Finite(finish))
            return false;
        const double a=Internal::Dot(start,h), b=Internal::Dot(finish,h), length=tFar-tNear;
        if (!std::isfinite(a) || !std::isfinite(b))
            return false;
        // For finite length and extinction <= DBL_MAX, |z| >= 72 throughout
        // implies tau < denorm_min even in the most extreme valid unit scales.
        if (a>=72.0 || b<=-72.0)
            return Neutral(out);
        // Compute transverse radius at the sample closest to the centre. This
        // avoids taking a difference between two large squared distances.
        const Vec3 anchor=(a>=0.)?start:((b<=0.)?finish:at(std::clamp(tNear+(-a/speed),tNear,tFar)));
        if (!Detail::Finite(anchor))
            return false;
        const double r=std::hypot(Det(anchor.y,h.z,anchor.z,h.y),
            Det(anchor.z,h.x,anchor.x,h.z),Det(anchor.x,h.y,anchor.y,h.x));
        if (!std::isfinite(r))
            return false;
        if (r>=72.0)
            return Neutral(out);

        constexpr double logSqrtPiOverTwo=.22579135264472743236;
        constexpr double invSqrtTwo=.7071067811865475244;
        const double width=length*speed;
        double logLength;
        if (width*(1.0+(std::max)(std::abs(a),std::abs(b)))<1.e-3)
        {
            // Small-interval evaluation of the same integral. Directly
            // subtracting CDFs here loses the entire signal for tiny lengths.
            // Midpoint expansion; the omitted fourth-order relative term is
            // at most a few double-precision ulps at this threshold.
            const double m=std::fma(.5,width,a);
            const double shape=(width*m)*(width*m)-width*width;
            logLength=std::log(length)-.5*m*m+std::log1p(shape/24.);
        }
        else
        {
            if (!(b>a))
                return false;
            double logDifference;
            if (a<0.0 && b>0.0)
                logDifference=std::log(std::erf(b*invSqrtTwo)+std::erf(-a*invSqrtTwo));
            else
            {
                const double lo=(a>=0.0)?a:-b, hi=(a>=0.0)?b:-a;
                const double l=LogTail(lo),u=LogTail(hi);
                logDifference=l+std::log(-std::expm1(u-l));
            }
            logLength=logSqrtPiOverTwo-std::log(speed)+logDifference;
        }
        const double logTau=std::log(s.extinction)-.5*r*r+logLength;
        if (!std::isfinite(logTau))
            return false;
        const double tau=std::exp(logTau);
        if (!std::isfinite(tau))
            return false;
        out={tau,std::exp(-tau)};
        return true;
    }
}
