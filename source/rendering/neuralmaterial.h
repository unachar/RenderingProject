#pragma once
#include "materialasset.h"
#include <vector>

class MaterialGraph;
struct ID3D12GraphicsCommandList;

namespace NeuralMaterial
{
    // Extends an existing VM program with a compatible, explicitly enabled model.
    uint64_t AppendModel(const std::filesystem::path& material, const MaterialGraph& graph,
                         std::vector<std::array<float, 4>>& texels);
    void Draw(AssetHandle material, const MaterialGraph& graph);
    void Execute(ID3D12GraphicsCommandList* commands);
    void Shutdown();
}
