#ifndef NEURAL_GI_VISIBILITY_INCLUDED
#define NEURAL_GI_VISIBILITY_INCLUDED

#define NEURAL_GI_CELL_COUNT (1u << 16)
#define NEURAL_GI_CELL_BYTES 32u

#ifndef __cplusplus
#if NEURAL_GI_VISIBILITY
RWByteAddressBuffer NeuralGiVisibilityCells : register(u0, space17);

[numthreads(64, 1, 1)]
void ClearNeuralGiVisibility(uint3 id : SV_DispatchThreadID)
{
    if (id.x < NEURAL_GI_CELL_COUNT)
    {
        const uint address = id.x * NEURAL_GI_CELL_BYTES;
        NeuralGiVisibilityCells.Store4(address, 0);
        NeuralGiVisibilityCells.Store4(address + 16u, 0);
    }
}

float EvaluateNeuralGiVisibility(uint instance, uint primitive, uint light, uint seed, float3 position,
                                 float3 normal, float3 direction, float range, bool localLight)
{
    // Near a local light the ray direction changes rapidly across a cell.
    if (any(!isfinite(position)) || any(abs(position) > 1000000.0f) || any(!isfinite(normal)) ||
        (localLight && range < 0.75f))
    {
        return TraceBounceVisibility(position, normal, direction, range);
    }
    const float3 cellPosition = position * (localLight ? 16.0f : 8.0f);
    const uint3 cell = asuint((int3)floor(cellPosition));
    const uint normalSide = (dot(normal, direction) > 0.2f ? 1u : 0u) +
                            (normal.x < 0.0f ? 2u : 0u) + (normal.y < 0.0f ? 4u : 0u) +
                            (normal.z < 0.0f ? 8u : 0u);
    uint hash = ReflectionHash(cell.x ^ ReflectionHash(cell.y ^ ReflectionHash(cell.z)));
    hash = ReflectionHash(hash ^ instance);
    hash = ReflectionHash(hash ^ primitive);
    hash = ReflectionHash(hash ^ (16u * light + normalSide));
    const uint address = (hash & (NEURAL_GI_CELL_COUNT - 1u)) * NEURAL_GI_CELL_BYTES;
    const uint key = hash | 1u;
    uint owner = NeuralGiVisibilityCells.Load(address);
    if (owner == 0u)
    {
        NeuralGiVisibilityCells.InterlockedCompareExchange(address, 0u, key, owner);
        owner = owner == 0u ? key : owner;
    }
    if (owner != key)
    {
        return TraceBounceVisibility(position, normal, direction, range);
    }

    // A fixed radial basis hidden layer and four learned visibility means.
    const float3 relative = frac(cellPosition);
    const float4 features = saturate(1.0f - float4(
        distance(relative, float3(0.2f, 0.2f, 0.2f)), distance(relative, float3(0.8f, 0.8f, 0.2f)),
        distance(relative, float3(0.8f, 0.2f, 0.8f)), distance(relative, float3(0.2f, 0.8f, 0.8f))));
    uint anchor = features.y > features.x ? 1u : 0u;
    anchor = features.z > features[anchor] ? 2u : anchor;
    anchor = features.w > features[anchor] ? 3u : anchor;
    const uint4 samples = NeuralGiVisibilityCells.Load4(address + 4u);
    const uint4 count = samples >> 16u;
    const uint4 visible = samples & 65535u;
    const uint evidence = NeuralGiVisibilityCells.Load(address + 20u);
    const bool verificationRay = (ReflectionHash(seed ^ hash) & 7u) == 0u;
    if (!verificationRay && count[anchor] >= 12u && (evidence == 1u || evidence == 2u))
    {
        const float4 trained = features * step(1.0f, float4(count));
        const float weight = dot(trained, 1.0f);
        const float estimate = dot(trained, float4(visible) / max(float4(count), 1.0f)) / max(weight, 1e-5f);
        if (estimate >= 0.98f && evidence == 1u)
        {
            return 1.0f;
        }
        if (estimate <= 0.02f && evidence == 2u)
        {
            return 0.0f;
        }
    }

    const float actual = TraceBounceVisibility(position, normal, direction, range);
    uint ignored;
    NeuralGiVisibilityCells.InterlockedOr(address + 20u, actual > 0.0f ? 1u : 2u, ignored);
    // Compare/exchange keeps each visibility sum paired with its sample count.
    if (count[anchor] < 65535u)
    {
        NeuralGiVisibilityCells.InterlockedCompareExchange(address + 4u * (1u + anchor), samples[anchor],
            samples[anchor] + 65536u + uint(actual), ignored);
    }
    return actual;
}
#endif
#endif

#endif
