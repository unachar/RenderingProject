#pragma once
#include "pch.h"
#include <DirectXCollision.h>

// The condensate of the NaturalScience gas field as a 3D texture for the froxel fog.
// Each texel is the extinction coefficient sigma_ext [1/m] of one field cell (R16_FLOAT, x fastest, then y, then z).
// Gas itself is treated as transparent; only suspended droplets and ice crystals scatter light.
class GasVolumeTexture
{
  public:
    // True while the science side simulates a gas field. Cheap; safe to call before Upload.
    static bool Wanted();
    // Copies the latest field into the texture when the simulation advanced. Leaves the texture readable by
    // pixel and non-pixel shaders. Skips the copy while the previous upload is still in flight.
    static void Upload(ID3D12Device* device, ID3D12GraphicsCommandList* commands);
    // The texture, or nullptr before the first upload or after the field went away.
    static ID3D12Resource* Resource();
    // World-space box the texture covers (1 world unit = 1 m, as in the gas field).
    static const DirectX::BoundingBox& Bounds();
    static void Shutdown();
};
