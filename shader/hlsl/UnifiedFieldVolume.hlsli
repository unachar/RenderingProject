#ifndef UNIFIED_FIELD_VOLUME_HLSLI
#define UNIFIED_FIELD_VOLUME_HLSLI

// Resource-free scalar reference for linear radiance. Process segments from camera
// to background in metres. Absorption and out-scattering are in m^-1, and emission
// is radiance per metre. The caller supplies visibility times light-path
// transmittance; this include traces no shadows and samples no textures.
static const uint UnifiedFieldVolumeMaxSegments = 1024u;

struct UnifiedFieldVolumeSegment
{
    float lengthMetres;
    float absorptionPerMetre;
    float scatteringPerMetre;
    float emissionPerMetre;
    float incident; // Angularly integrated incoming radiance.
    float lightThroughput;
    float cosTheta;  // Dot(camera-to-sample direction, sample-to-light direction).
    float asymmetry;
};

struct UnifiedFieldVolumeState
{
    float opticalDepth;
    float depthResidual;
    float mediumRadiance; // Premultiplied radiance arriving at the camera, accumulated front-to-back.
    uint segments;
};

UnifiedFieldVolumeState UnifiedFieldVolumeBegin()
{
    return (UnifiedFieldVolumeState)0;
}

// Same normalized HG and angle convention as CloudHGg / PrepareFogHG, without
// their texture/constant-buffer dependencies. Call only with |g|<1 and |mu|<=1.
float UnifiedFieldVolumePhase(float mu, float g)
{
    const float a = abs(g);
    const float aligned = g < 0.f ? -mu : mu;
    const float delta = 1.f - a;
    const float inv = rsqrt(delta * delta + 2.f * a * (1.f - aligned));
    return ((0.07957747154594767f * delta * (1.f + a)) * inv * inv) * inv;
}

float UnifiedFieldVolumeThroughput(float value, float depth)
{
    if (depth < 60.f)
        return value * exp(-depth);
    // Keep ordinary HDR contributions even when exp(-depth) would underflow
    // before multiplication. This is not a termination threshold.
    precise float halfDepth = 0.5f * depth;
    precise float oneHalfT = exp(-halfDepth);
    precise float attenuated = (value * oneHalfT) * oneHalfT;
    return attenuated;
}

float UnifiedFieldVolumeIntegratedLength(float lengthMetres, float extinction, float tau)
{
    // (1 - exp(-tau)) / tau, including τ=0. The fifth-degree series
    // avoids both cancellation and division by a near-zero coefficient.
    if (tau < 0.125f)
    {
        return lengthMetres * (1.f + tau * (-0.5f + tau * (1.f / 6.f + tau *
               (-1.f / 24.f + tau * (1.f / 120.f - tau / 720.f)))));
    }
    return (1.f - exp(-tau)) / extinction;
}

bool UnifiedFieldVolumeFinite(float value)
{
    // Test exponent bits independently of the shader compiler's math mode.
    return (asuint(value) & 0x7f800000u) != 0x7f800000u;
}

bool UnifiedFieldVolumeAppend(inout UnifiedFieldVolumeState state, UnifiedFieldVolumeSegment s)
{
    if (state.segments >= UnifiedFieldVolumeMaxSegments ||
        !UnifiedFieldVolumeFinite(s.lengthMetres) || !UnifiedFieldVolumeFinite(s.absorptionPerMetre) ||
        !UnifiedFieldVolumeFinite(s.scatteringPerMetre) || !UnifiedFieldVolumeFinite(s.emissionPerMetre) ||
        any(float4(s.lengthMetres, s.absorptionPerMetre, s.scatteringPerMetre, s.emissionPerMetre) < 0.f) ||
        !UnifiedFieldVolumeFinite(s.incident) || s.incident < 0.f ||
        !(s.lightThroughput >= 0.f && s.lightThroughput <= 1.f) ||
        !(s.cosTheta >= -1.f && s.cosTheta <= 1.f) || !(s.asymmetry > -1.f && s.asymmetry < 1.f))
        return false;
    if (s.lengthMetres == 0.f)
    {
        ++state.segments;
        return true;
    }

    const float extinction = s.absorptionPerMetre + s.scatteringPerMetre;
    const float tau = extinction * s.lengthMetres;
    // Unlike the double CPU reference, the shader requires finite intermediate
    // coefficients, depths and local sources. Report range failures, never clamp
    // the radiance or silently bypass segments with bright emitters.
    if (!UnifiedFieldVolumeFinite(extinction) || !UnifiedFieldVolumeFinite(tau))
        return false;

    const float effectiveLength = UnifiedFieldVolumeIntegratedLength(s.lengthMetres, extinction, tau);
    const float emitted = s.emissionPerMetre * effectiveLength;
    float scattered = 0.f;
    if (s.lightThroughput > 0.f && s.incident > 0.f && s.scatteringPerMetre > 0.f)
    {
        const float phase = UnifiedFieldVolumePhase(s.cosTheta, s.asymmetry);
        const float interaction = s.scatteringPerMetre * effectiveLength;
        scattered = (interaction * (s.incident * s.lightThroughput)) * phase;
    }
    const float added = UnifiedFieldVolumeThroughput(emitted, state.opticalDepth) +
                        UnifiedFieldVolumeThroughput(scattered, state.opticalDepth);
    const float nextRadiance = state.mediumRadiance + added;

    // Preserve many thin segments whose exp(-tau) individually rounds to one.
    precise float corrected = tau - state.depthResidual;
    precise float nextDepth = state.opticalDepth + corrected;
    precise float nextResidual = (nextDepth - state.opticalDepth) - corrected;
    if (!UnifiedFieldVolumeFinite(nextDepth) || !UnifiedFieldVolumeFinite(nextRadiance))
        return false;
    state.opticalDepth = nextDepth;
    state.depthResidual = nextResidual;
    state.mediumRadiance = nextRadiance;
    ++state.segments;
    return true;
}

// Result channels are (transmittance, premultiplied medium radiance, composited
// radiance). Apply background once, after every ordered segment, in linear space.
bool UnifiedFieldVolumeFinish(UnifiedFieldVolumeState state, float background, inout float3 result)
{
    if (!UnifiedFieldVolumeFinite(background) || background < 0.f)
        return false;
    const float composited = state.mediumRadiance + UnifiedFieldVolumeThroughput(background, state.opticalDepth);
    if (!UnifiedFieldVolumeFinite(composited))
        return false;
    result = float3(exp(-state.opticalDepth), state.mediumRadiance, composited);
    return true;
}

#endif
