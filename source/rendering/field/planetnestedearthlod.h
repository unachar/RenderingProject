#pragma once

#include "fieldcore.h"
#include <array>
#include <cfenv>
#include <cstddef>
#include <span>

// Certify a terrain replacement on paired affine subtriangles from a common
// domain overlay. Both sides must cover the same leaf; if topology crosses an
// old triangle edge, split there first. Matching vertex indices is NOT proof
// of correspondence. Supply vertices in the SAME camera frame (positive Z
// forward), subtracting the camera in double before packing. This tests the
// geometric replacement, not motion vectors, disocclusion, lighting or shading.
//
// A budget is measured in pixels on each axis (L-infinity). All corners must
// be at/in front of the near plane: near-clipped input is never certified.
// The caller retains the existing closed render cohort unless *all* affected
// leaves are certified and a complete candidate can be published. A failure
// to certify is not proof of a visible pop. This policy issues no draw/upload.
namespace UnifiedField::PlanetNestedEarthLod
{
    struct TrianglePair {std::array<Vec3,3> displayed{},candidate{};};
    struct Lens {double focalXPixels{},focalYPixels{},nearMetres{};};
    struct Bound {double maxAxisPixels{};};
    struct Decision {std::size_t worstPair{};double maxAxisPixels{};bool certified{};};
    enum class Status {Ok,InvalidInput,NearClip,OutOfRange,UnsupportedMath};

    namespace Detail
    {
        // Conservative intervals require normal IEEE rounding and gradual
        // underflow (no fast-math/reassociation). Overflow/vanishing positive
        // denominator fails closed. The given binary64 vertex positions are
        // the exact inputs; previous transforms/packing need their own guard.
        constexpr double inf=std::numeric_limits<double>::infinity();
        static_assert(std::numeric_limits<double>::is_iec559);
        inline bool supportedMath() noexcept
        {
#if defined(__FAST_MATH__) || (defined(_M_FP_FAST) && _M_FP_FAST) || (defined(__FINITE_MATH_ONLY__) && __FINITE_MATH_ONLY__)
            return false;
#else
            // Refuse nondefault rounding and CPU flush/denormals-are-zero
            // modes, including those selected by a host at runtime.
            if(std::fegetround()!=FE_TONEAREST) return false;
            volatile double smallestNormal=std::numeric_limits<double>::min();
            volatile double half=smallestNormal*.5;
            return half>0;
#endif
        }
        struct Range{double lo,hi;};
        inline double down(double x){return std::nextafter(x,-inf);}
        inline double up(double x){return std::nextafter(x,inf);}
        inline Range product(double x,double y){const double p=x*y;return {down(p),up(p)};}
        inline Range plus(Range a,Range b){return {down(a.lo+b.lo),up(a.hi+b.hi)};}
        inline Range minus(Range a,Range b){return {down(a.lo-b.hi),up(a.hi-b.lo)};}
        inline bool finite(Range a){return std::isfinite(a.lo)&&std::isfinite(a.hi);}
        inline bool lensOK(Lens v)
        {return std::isfinite(v.focalXPixels)&&v.focalXPixels>0&&std::isfinite(v.focalYPixels)&&v.focalYPixels>0&&
            std::isfinite(v.nearMetres)&&v.nearMetres>0;}
    }

    // For barycentrics l_i the displacement on each axis divided by focal
    // length is (Xnew*Zold - Xold*Znew)/(Znew*Zold). Expand both quadratics
    // in l_i^2 and l_i*l_j. All six denominator coefficients are positive;
    // the quotient is therefore a convex combination of the six corresponding
    // numerator/denominator ratios. Bounding their magnitudes bounds the entire
    // triangle, including interior movement missed by testing the vertices.
    [[nodiscard]] inline Status Evaluate(const TrianglePair& t,Lens lens,Bound& out) noexcept
    {
        if(!Detail::supportedMath()) return Status::UnsupportedMath;
        if(!Detail::lensOK(lens)) return Status::InvalidInput;
        bool same=true;
        for(unsigned i=0;i<3;++i)
        {
            const auto a=t.displayed[i],b=t.candidate[i];
            if(!UnifiedField::Detail::Finite(a)||!UnifiedField::Detail::Finite(b)) return Status::InvalidInput;
            if(a.z<lens.nearMetres||b.z<lens.nearMetres) return Status::NearClip;
            same=same&&a.x==b.x&&a.y==b.y&&a.z==b.z;
        }
        double bound=0;
        if(!same)
        for(unsigned i=0;i<3;++i)for(unsigned j=i;j<3;++j)
        {
            const auto a=t.displayed[i],b=t.candidate[i],c=t.displayed[j],d=t.candidate[j];
            auto den=Detail::product(b.z,c.z);
            if(i!=j) den=Detail::plus(den,Detail::product(d.z,a.z));
            if(!Detail::finite(den)||den.lo<=0) return Status::OutOfRange;
            for(auto coord:{&Vec3::x,&Vec3::y})
            {
                auto num=Detail::minus(Detail::product(b.*coord,c.z),Detail::product(a.*coord,d.z));
                if(i!=j) num=Detail::plus(num,Detail::minus(Detail::product(d.*coord,a.z),Detail::product(c.*coord,b.z)));
                if(!Detail::finite(num)) return Status::OutOfRange;
                const auto ratio=Detail::up((std::max)(std::abs(num.lo),std::abs(num.hi))/den.lo);
                const auto pix=Detail::up(ratio*(coord==&Vec3::x?lens.focalXPixels:lens.focalYPixels));
                if(!std::isfinite(pix)) return Status::OutOfRange;
                bound=(std::max)(bound,pix);
            }
        }
        out={bound};return Status::Ok;
    }

    // Input pairs (one or more per leaf) must be the complete affected set for
    // a cohort-level claim. Absent/skipped leaves and unrelated camera poses
    // cannot be validated here. All failures leave the previous output intact.
    [[nodiscard]] inline Status Assess(std::span<const TrianglePair> pairs,Lens lens,double budgetPixels,
                                        Decision& out) noexcept
    {
        if(pairs.empty()||!std::isfinite(budgetPixels)||budgetPixels<0) return Status::InvalidInput;
        Decision r{};
        for(std::size_t i=0;i<pairs.size();++i)
        {
            Bound b;const auto st=Evaluate(pairs[i],lens,b);
            if(st!=Status::Ok) return st;
            if(b.maxAxisPixels>r.maxAxisPixels){r.maxAxisPixels=b.maxAxisPixels;r.worstPair=i;}
        }
        r.certified=r.maxAxisPixels<=budgetPixels;out=r;return Status::Ok;
    }
}
