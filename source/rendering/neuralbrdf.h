#pragma once

struct ID3D12Resource;
struct MaterialAssetData;

namespace NeuralBrdf
{
    bool& LinAlgEnabled();
    bool DrawControls();
    bool Render(ID3D12Resource* target, unsigned uavIndex, const MaterialAssetData& material,
                float yaw, float pitch, float distance, float intensity);
    void Shutdown();
}
