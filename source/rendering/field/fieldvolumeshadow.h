#pragma once

#include "fieldvolumeray.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace UnifiedField::FieldVolumeShadow
{
    using Status = FieldVolumeRay::Status;

    struct LightPath
    {
        Vec3 toLight{0, 0, 1};                // Sample-to-light direction in the same local metre frame.
        FieldVolumeRay::Interval interval{}; // Caller-clipped finite segment inside the field.
        double geometryVisibility = 1;       // [0,1] from visibility outside this solver.
    };

    // Share across all nested light rays for one view path or workload. The
    // budget charges actual field evaluations, including those before failure.
    struct SampleBudget
    {
        std::size_t remaining = 0;
    };

    // For point lights, ignore all media beyond the emitter. The supplied
    // interval is already clipped against the volume domain (it must be finite).
    // For directional lights construct LightPath directly using the exit
    // distance from the finite field domain; do not simulate an infinite march.
    [[nodiscard]] inline Status MakePointPath(Vec3 p, Vec3 light, FieldVolumeRay::Interval interval,
                                              double geometryVisibility, LightPath& out) noexcept
    {
        const Vec3 offset = UnifiedField::Detail::Relative(light, p);
        if (!UnifiedField::Detail::Finite(offset) || !std::isfinite(interval.nearMetres) ||
            !std::isfinite(interval.farMetres) ||
            !(interval.nearMetres >= 0 && interval.farMetres >= interval.nearMetres) ||
            !(geometryVisibility >= 0 && geometryVisibility <= 1))
            return Status::InvalidInput;
        const double distance = std::hypot(offset.x, offset.y, offset.z);
        if (!UnifiedField::Detail::PositiveLength(distance))
            return Status::InvalidInput;
        out = {offset, {(std::min)(interval.nearMetres, distance), (std::min)(interval.farMetres, distance)},
               geometryVisibility};
        return Status::Ok;
    }

    // Compute the direct-light beam transmittance from the sample toward the
    // emitter. Only ExtinctionPerMetre samples are accepted. Light-path emission
    // and light scattered INTO this beam are not part of direct single scatter.
    // No camera-view empty certificates may be substituted for light-ray data.
    // This reuses the CPU metre/midpoint/Beer–Lambert integrator, and leaves the
    // caller output unchanged on failure.
    template<class EvaluateExtinction>
    [[nodiscard]] Status Transmittance(FieldVolumeRay::Ray ray, FieldVolumeRay::Interval interval,
                                       FieldVolumeRay::Options options, EvaluateExtinction&& extinction,
                                       double& out, SampleBudget* shared = nullptr)
    {
        bool exhausted = false;
        VolumeOptics::Result result;
        const auto status = FieldVolumeRay::Integrate(ray, interval, options, [&](Vec3 position)
        {
            FieldVolumeRay::OpticalSample attenuation;
            if (shared)
            {
                if (shared->remaining == 0)
                {
                    exhausted = true;
                    attenuation.extinction = {}; // Stops the underlying evaluator without a second path.
                    return attenuation;
                }
                --shared->remaining;
            }
            attenuation.extinction = extinction(position);
            return attenuation;
        }, 0.0, result);
        if (exhausted)
            return Status::BudgetExceeded;
        if (status == Status::Ok)
            out = result.transmittance;
        return status;
    }

    // Set only the direction and throughput of the view sample's DIRECT
    // scattering source. It does not dim local emission, modify view extinction
    // or apply attenuation to ambient/multiple scattering. View attenuation
    // is still independently integrated once along the camera ray.
    template<class EvaluateExtinction>
    [[nodiscard]] Status ApplyLightPath(Vec3 position, const LightPath& light, FieldVolumeRay::Options options,
                                        EvaluateExtinction&& extinction, SampleBudget& shared,
                                        FieldVolumeRay::OpticalSample& inOut)
    {
        if (!(light.geometryVisibility >= 0 && light.geometryVisibility <= 1))
            return Status::InvalidInput;
        double transmittance = 0;
        const auto status = Transmittance({position, light.toLight}, light.interval, options,
                                          std::forward<EvaluateExtinction>(extinction), transmittance, &shared);
        if (status == Status::Ok)
        {
            inOut.toLight = light.toLight;
            inOut.lightThroughput = transmittance * light.geometryVisibility;
        }
        return status;
    }
}
