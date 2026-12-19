#pragma once

#include "planetwateroptics.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <variant>

namespace UnifiedField::PlanetWaterCompose
{
    // In the active jittered camera's reverse-Z convention: clear is 0 and
    // nearer means larger. The water interval is certified by the caller,
    // not re-created from a single approximate ray/surface sample.
    struct Depths
    {
        double opaqueReverseZ=0;
        double waterFarReverseZ=0;
        double waterNearReverseZ=0;
    };

    struct CameraMedia
    {
        // Already integrated from the camera ONLY to the visible interface.
        Vec3 scattered;
        Vec3 transmittance{1,1,1};
    };

    // Distinct radiance domains. None of these may be an already-composited
    // pixel containing the camera-to-water medium a second time.
    struct ReflectionIncidentRgb { Vec3 value; }; // At interface, on the incident/viewer side.
    struct UnfoggedReceiverRgb { Vec3 value; };    // At the underwater receiver, before its water leg.
    struct ExteriorIncidentRgb { Vec3 value; };    // At interface, after exterior transport only.

    struct ReflectedRay
    {
        Vec3 lookupDirection; // From the interface toward the sampled emitter or environment.
        ReflectionIncidentRgb incidentAtInterface;
    };

    struct SubmergedRay
    {
        Vec3 lookupDirection; // Snell direction, not the active opaque screen-pixel ray.
        UnfoggedReceiverRgb receiver;
        PlanetWaterOptics::WaterPath path; // Metric distance of this ray's actual water segment.
    };

    struct ExteriorRay
    {
        Vec3 lookupDirection; // Snell direction into the exterior (only for an underwater viewer).
        ExteriorIncidentRgb incidentAtInterface;
    };

    using Transmission=std::variant<std::monostate,SubmergedRay,ExteriorRay>;

    struct Query
    {
        Depths depth;
        PlanetWaterOptics::InterfaceQuery boundary;
        CameraMedia camera;
        std::optional<ReflectedRay> reflected;
        Transmission transmitted;
    };

    struct Result
    {
        Vec3 surfaceRadiance; // Before the camera-side medium.
        Vec3 sceneRadiance;   // Linear HDR at the camera; the front medium is already applied.
    };

    enum class Status : std::uint8_t
    {
        Composed, Occluded, AmbiguousDepth, InvalidInput, InterfaceIndeterminate,
        MissingSample, MismatchedRay, UnsupportedPath, NonRepresentable
    };

    namespace Detail
    {
        [[nodiscard]] inline bool Rgb(Vec3 v) noexcept
        {
            return v.x>=0.0 && v.y>=0.0 && v.z>=0.0 && UnifiedField::Detail::Finite(v);
        }

        [[nodiscard]] inline bool CameraValid(const CameraMedia& f) noexcept
        {
            return Rgb(f.scattered) && Rgb(f.transmittance) && f.transmittance.x<=1.0 &&
                   f.transmittance.y<=1.0 && f.transmittance.z<=1.0;
        }

        [[nodiscard]] inline bool Direction(Vec3 submitted,Vec3 expected) noexcept
        {
            Vec3 unit;
            if(!PlanetWaterOptics::Detail::Unit(submitted,unit))
                return false;
            // This is a CPU reference for an actual ray, not permission to
            // pick a neighboring texel or use a direction from a different
            // geometry hit. The caller still owns provenance and visibility.
            constexpr double maxDirectionError=1e-8;
            return std::hypot(unit.x-expected.x,unit.y-expected.y,unit.z-expected.z)<=maxDirectionError;
        }

        [[nodiscard]] inline Status Attenuate(const SubmergedRay& s,Vec3& out) noexcept
        {
            if(!Rgb(s.receiver.value))
                return Status::InvalidInput;
            const std::array<double,3> radiance{s.receiver.value.x,s.receiver.value.y,s.receiver.value.z};
            const std::array<double,3> sigma{s.path.absorptionPerMetre.x,s.path.absorptionPerMetre.y,
                                             s.path.absorptionPerMetre.z};
            std::array<double,3> transmitted{};
            for(std::size_t i=0;i<transmitted.size();++i)
            {
                VolumeOptics::Segment medium;
                medium.lengthMetres=s.path.lengthMetres;
                medium.absorptionPerMetre=sigma[i];
                VolumeOptics::Result probe;
                // Keep attenuation and HDR radiance in the existing solver,
                // not T rounded to zero then multiplied by a bright receiver.
                const auto status=VolumeOptics::Integrate(&medium,1,radiance[i],probe);
                if(status!=VolumeOptics::Status::Ok)
                    return status==VolumeOptics::Status::NonRepresentable ? Status::NonRepresentable : Status::InvalidInput;
                transmitted[i]=probe.radiance;
            }
            out={transmitted[0],transmitted[1],transmitted[2]};
            return Status::Composed;
        }
    }

    // Portable composition only: no ray or texture lookup, no unfogging, no
    // BRDF/waves, no ambient trick or artificial sea-floor estimate. The
    // caller supplies valid, independently resolved rays and view transport.
    // Non-Composed never modifies out (including the previous opaque pixel).
    // Absent/unused samples are only required for a branch carrying power.
    [[nodiscard]] inline Status Compose(const Query& q,Result& out) noexcept
    {
        const auto& z=q.depth;
        if(!(z.opaqueReverseZ>=0.0 && z.opaqueReverseZ<=1.0 &&
             z.waterFarReverseZ>0.0 && z.waterFarReverseZ<=z.waterNearReverseZ && z.waterNearReverseZ<=1.0))
            return Status::InvalidInput;
        if(z.opaqueReverseZ>=z.waterNearReverseZ)
            return Status::Occluded; // Exact ties preserve the original foreground.
        if(z.opaqueReverseZ>=z.waterFarReverseZ)
            return Status::AmbiguousDepth;
        if(!Detail::CameraValid(q.camera))
            return Status::InvalidInput;

        PlanetWaterOptics::InterfaceResult boundary;
        const auto result=PlanetWaterOptics::EvaluateInterface(q.boundary,boundary);
        if(result!=PlanetWaterOptics::Status::Ok)
            return result==PlanetWaterOptics::Status::InvalidInput ? Status::InvalidInput : Status::InterfaceIndeterminate;
        Vec3 reflection,transmission;
        if(boundary.reflectance>0.0)
        {
            if(!q.reflected)
                return Status::MissingSample;
            if(!Detail::Direction(q.reflected->lookupDirection,boundary.reflected))
                return Status::MismatchedRay;
            reflection=q.reflected->incidentAtInterface.value;
            if(!Detail::Rgb(reflection))
                return Status::InvalidInput;
        }

        const bool above=q.boundary.from==PlanetWaterOptics::Side::Air;
        if(boundary.transmittance>0.0)
        {
            if(std::holds_alternative<std::monostate>(q.transmitted))
                return Status::MissingSample;
            if(above)
            {
                const auto* sample=std::get_if<SubmergedRay>(&q.transmitted);
                if(!sample)
                    return Status::UnsupportedPath;
                if(!Detail::Direction(sample->lookupDirection,boundary.refracted))
                    return Status::MismatchedRay;
                const auto attenuation=Detail::Attenuate(*sample,transmission);
                if(attenuation!=Status::Composed)
                    return attenuation;
            }
            else
            {
                const auto* sample=std::get_if<ExteriorRay>(&q.transmitted);
                if(!sample)
                    return Status::UnsupportedPath;
                if(!Detail::Direction(sample->lookupDirection,boundary.refracted))
                    return Status::MismatchedRay;
                transmission=sample->incidentAtInterface.value;
                if(!Detail::Rgb(transmission))
                    return Status::InvalidInput;
            }
        }

        // The geometric ray went from camera medium ni to source medium nt.
        // Radiance actually comes back across nt -> ni: L/n² is invariant in
        // lossless transport apart from the Fresnel power coefficient.
        const double ni=above?q.boundary.indices.air:q.boundary.indices.water;
        const double nt=above?q.boundary.indices.water:q.boundary.indices.air;
        const double ratio=ni/nt;
        const double transmissionGain=boundary.transmittance*(ratio*ratio);
        const Vec3 surface{
            std::fma(transmissionGain,transmission.x,boundary.reflectance*reflection.x),
            std::fma(transmissionGain,transmission.y,boundary.reflectance*reflection.y),
            std::fma(transmissionGain,transmission.z,boundary.reflectance*reflection.z)};
        const Vec3 scene{
            std::fma(q.camera.transmittance.x,surface.x,q.camera.scattered.x),
            std::fma(q.camera.transmittance.y,surface.y,q.camera.scattered.y),
            std::fma(q.camera.transmittance.z,surface.z,q.camera.scattered.z)};
        if(!Detail::Rgb(surface) || !Detail::Rgb(scene))
            return Status::NonRepresentable;
        out={surface,scene};
        return Status::Composed;
    }
}
