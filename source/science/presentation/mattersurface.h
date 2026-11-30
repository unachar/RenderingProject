#pragma once

#include "ecs.h"
#include <DirectXMath.h>

namespace Science
{
    struct MatterSurfaceSample
    {
        DirectX::XMFLOAT4 Emission{}; // Linear RGB, with automatic surface shading enabled in w.
        DirectX::XMFLOAT4 Properties{}; // Kelvin, solid iron oxide fraction, liquid fraction, liquid water fraction.
    };

    class MatterSurface
    {
      public:
        static void Update();
        static const MatterSurfaceSample* Sample(EntityID entity);
    };
}
