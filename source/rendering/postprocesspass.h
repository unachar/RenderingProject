#pragma once
#include "rendertargets.h"

class PostProcessPass : protected RenderTargets
{
  public:
    static void UpdateCameraConstants();
    static void ApplyPostProcess(const PostProcessComponent& config, bool postProcessEnabled = true);
    static void ApplyAntiAliasing();
    static void ReleasePlanetAtmosphere(bool gpuDrained);
};
