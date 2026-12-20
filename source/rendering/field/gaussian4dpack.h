#pragma once

#include "gaussian4d.h"
#include "planetframe.h"

#include <cstddef>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace UnifiedField::Gaussian4DPack
{
    // t0 of UnifiedGaussian4DSliceCS. Velocities are metres per second; RGB is
    // linear and extinction is a peak coefficient per metre, not blend opacity.
    struct Record
    {
        float x,y,z,meanTime;
        float vx,vy,vz,sigmaTime;
        float sx,sy,sz,extinction;
        float r,g,b,pad;
    };
    static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
    static_assert(std::is_standard_layout_v<Record> && std::is_trivially_copyable_v<Record>);
    static_assert(sizeof(Record)==64 && offsetof(Record,meanTime)==12 && offsetof(Record,vx)==16 &&
                  offsetof(Record,sigmaTime)==28 && offsetof(Record,sx)==32 && offsetof(Record,extinction)==44 &&
                  offsetof(Record,r)==48 && offsetof(Record,pad)==60);
    inline constexpr std::size_t MaxRecords=65536, MaxBytes=MaxRecords*sizeof(Record);
    enum class Status { Ok, InvalidInput, PrecisionLoss, BudgetExceeded };

    namespace PackDetail
    {
        constexpr double FloatMax=double((std::numeric_limits<float>::max)());
        constexpr double FloatMin=double((std::numeric_limits<float>::min)());

        // Reject values that may be flushed to zero by the shader, and check
        // bounds BEFORE a narrowing cast. Zero itself is exactly representable.
        inline bool Scalar(double value,float& out) noexcept
        {
            const double a=std::abs(value);
            if (!(a<=FloatMax) || (a!=0 && a<FloatMin)) return false;
            out=static_cast<float>(value);
            return true;
        }

        inline bool Resolved(double value,double step) noexcept
        {
            float f;
            return std::abs(value)<=FloatMax*.25 && Scalar(value,f) &&
                   PlanetFrame::FrameDetail::HasStep(f,step);
        }

        inline bool Relative(double world,double origin,double step,float& out) noexcept
        {
            const double d=world-origin;
            if (!PlanetFrame::FrameDetail::HasStep(world,step) ||
                !PlanetFrame::FrameDetail::HasStep(origin,step) || !Resolved(d,step))
                return false;
            out=static_cast<float>(d);
            return true;
        }

        inline bool Axis(double world,double origin,double speed,double sigma,double timeRadius,
                         float& center,float& velocity,float& scale,double& timeStep) noexcept
        {
            const double step=sigma*.125;
            const double travel=std::abs(speed)*timeRadius;
            if (!Scalar(speed,velocity) || !Scalar(sigma,scale) || !Relative(world,origin,step,center))
                return false;
            // Quantization must still resolve the spatial footprint at both
            // ends of the active window, not just at the reference time. Using
            // the worst absolute sum also bounds the intermediate v*dt.
            if (!Resolved(std::abs(world-origin)+travel,step) ||
                !PlanetFrame::FrameDetail::HasStep(std::abs(world)+travel,step))
                return false;
            if (speed!=0.0)
                timeStep=(std::min)(timeStep,step/std::abs(speed));
            return true;
        }
    }

    // b0.TimeRelative uses exactly the same epoch as all records. minimumSigma
    // is the smallest active temporal sigma (seconds). For moving splats the
    // packer also checks that time quantization resolves their spatial motion
    // over their entire active window. Rebase the epoch before it gets large.
    [[nodiscard]] inline Status PackTime(double evaluationTime,double timeOrigin,double minimumSigma,
                                         float& output) noexcept
    {
        if (!(minimumSigma>0) || !std::isfinite(minimumSigma) ||
            !std::isfinite(evaluationTime) || !std::isfinite(timeOrigin))
            return Status::InvalidInput;
        float candidate;
        if (!PackDetail::Relative(evaluationTime,timeOrigin,minimumSigma*.125,candidate))
            return Status::PrecisionLoss;
        output=candidate;
        return Status::Ok;
    }

    // Only the new logical upload counts against byteBudget. No GPU dispatch,
    // fence ownership, descriptor publication or caller-owned scratch is implied.
    // Invalid/budget-limited input never publishes a partially rebuilt buffer.
    [[nodiscard]] inline Status Pack(std::span<const Gaussian4D::Primitive> input,Vec3 cameraOrigin,
                                     double timeOrigin,std::vector<Record>& output,std::size_t byteBudget=MaxBytes)
    {
        if (!UnifiedField::Detail::Finite(cameraOrigin) || !std::isfinite(timeOrigin))
            return Status::InvalidInput;
        if (input.size()>MaxRecords || input.size()>byteBudget/sizeof(Record))
            return Status::BudgetExceeded;
        try
        {
            std::vector<Record> candidate;
            candidate.reserve(input.size());
            for (const auto& p : input)
            {
                if (!Gaussian4D::Valid(p)) return Status::InvalidInput;
                Record r{};
                const double ts=4.*p.sigmaTime;
                double step=p.sigmaTime*.125;
                if (!PackDetail::Scalar(p.sigmaTime,r.sigmaTime) ||
                    !PackDetail::Scalar(p.extinction,r.extinction) || !PackDetail::Scalar(p.color.x,r.r) ||
                    !PackDetail::Scalar(p.color.y,r.g) || !PackDetail::Scalar(p.color.z,r.b) ||
                    !PackDetail::Axis(p.center.x,cameraOrigin.x,p.velocity.x,p.spatialSigma.x,ts,r.x,r.vx,r.sx,step) ||
                    !PackDetail::Axis(p.center.y,cameraOrigin.y,p.velocity.y,p.spatialSigma.y,ts,r.y,r.vy,r.sy,step) ||
                    !PackDetail::Axis(p.center.z,cameraOrigin.z,p.velocity.z,p.spatialSigma.z,ts,r.z,r.vz,r.sz,step) ||
                    !PackDetail::Relative(p.meanTime,timeOrigin,step,r.meanTime) ||
                    !PackDetail::Resolved(std::abs(p.meanTime-timeOrigin)+ts,step) ||
                    !PlanetFrame::FrameDetail::HasStep(std::abs(p.meanTime)+ts,step))
                    return Status::PrecisionLoss;
                candidate.push_back(r);
            }
            output.swap(candidate);
        }
        catch (const std::bad_alloc&) {return Status::BudgetExceeded;}
        catch (const std::length_error&) {return Status::BudgetExceeded;}
        return Status::Ok;
    }
}
