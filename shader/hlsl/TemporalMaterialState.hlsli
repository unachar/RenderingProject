#ifndef TEMPORAL_MATERIAL_STATE_HLSLI
#define TEMPORAL_MATERIAL_STATE_HLSLI

// Reserved between the static convergence counters and the inferred animation states.
static const uint kCurrentFrameMaterialState = 159u;

bool IsCurrentFrameMaterial(float historyAlpha)
{
    return (uint)round(saturate(historyAlpha) * 255.0f) == kCurrentFrameMaterialState;
}

#endif
