#pragma once
#include "planetfieldsplat.h"
#include "planetframe.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <new>
#include <span>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace UnifiedField::PlanetFieldSplatDraw
{
    // HLSL StructuredBuffer record: float4 centerRadius; float3 normal; uint material.
    // The centre is translated, not rotated: the consuming view transform must
    // not subtract the camera a second time. Lengths are physical metres.
    struct GpuSplat { float x, y, z, radius, nx, ny, nz; std::uint32_t material; };
    static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
    static_assert(std::is_standard_layout_v<GpuSplat> && std::is_trivially_copyable_v<GpuSplat>);
    static_assert(sizeof(GpuSplat)==32 && offsetof(GpuSplat,radius)==12 && offsetof(GpuSplat,nx)==16 &&
                  offsetof(GpuSplat,material)==28);
    inline constexpr std::size_t MaxSplats=65536, MaxPackedBytes=MaxSplats*sizeof(GpuSplat);
    enum class Status { Ok, InvalidInput, PrecisionLoss, BudgetExceeded };

    // Hard bound per draw. byteBudget limits only the candidate logical upload;
    // the retained previous vector and GPU resource/fence ownership are separate.
    // A successful empty batch clears the output. Failure leaves it untouched.
    [[nodiscard]] inline Status Pack(std::span<const PlanetFieldSplat::Splat> input,
                                     Vec3 cameraPlanetLocalMetres, std::vector<GpuSplat>& output,
                                     std::size_t byteBudget=MaxPackedBytes)
    {
        if (!UnifiedField::Detail::Finite(cameraPlanetLocalMetres)) return Status::InvalidInput;
        if (input.size()>MaxSplats || input.size()>byteBudget/sizeof(GpuSplat)) return Status::BudgetExceeded;
        try
        {
            std::vector<GpuSplat> next;
            next.reserve(input.size());
            for (const auto& sample : input)
            {
                const Vec3 p=sample.center, n=sample.normal;
                if (!UnifiedField::Detail::Finite(p) || !UnifiedField::Detail::Finite(n) ||
                    !UnifiedField::Detail::PositiveLength(sample.radius))
                    return Status::InvalidInput;
                const double norm=std::hypot(n.x,n.y,n.z);
                if (std::abs(norm-1.)>1.e-5) return Status::InvalidInput;

                // Reject before conversion: subnormal radii may be flushed on a device.
                if (sample.radius<double((std::numeric_limits<float>::min)()) ||
                    sample.radius>double((std::numeric_limits<float>::max)())*.25)
                    return Status::PrecisionLoss;
                const float radius=static_cast<float>(sample.radius);
                // Require several distinct positions across the support. A coarser
                // LOD/another origin is safer than vanishing or coincident discs.
                const double step=sample.radius*.125;
                const auto precise=[step](Vec3 v)
                {
                    return PlanetFrame::FrameDetail::HasStep(v.x,step) &&
                           PlanetFrame::FrameDetail::HasStep(v.y,step) &&
                           PlanetFrame::FrameDetail::HasStep(v.z,step);
                };
                if (!precise(p) || !precise(cameraPlanetLocalMetres)) return Status::PrecisionLoss;
                const Vec3 offset=UnifiedField::Detail::Relative(p,cameraPlanetLocalMetres);
                PlanetFrame::RenderVec3 relative;
                if (PlanetFrame::ToRenderFloat(offset,step,relative)!=PlanetFrame::Status::Ok)
                    return Status::PrecisionLoss;
                next.push_back({relative.x,relative.y,relative.z,radius,float(n.x/norm),float(n.y/norm),
                                float(n.z/norm),sample.material});
            }
            output.swap(next);
        }
        catch (const std::bad_alloc&) { return Status::BudgetExceeded; }
        catch (const std::length_error&) { return Status::BudgetExceeded; }
        return Status::Ok;
    }
}
