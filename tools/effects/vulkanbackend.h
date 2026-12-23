#pragma once
#include <string>
#include <vector>

// Niagara::UpdateGPU implemented with Vulkan. It runs the engine's generated compute shader unchanged except for
// register numbers, so a CPU emitter and a GPU emitter can be compared through the ordinary Runtime.
namespace EffectsTest
{
    void StartVulkan(const std::string& shaderDirectory);
    int StopVulkan(); // Returns the number of validation errors.
    size_t ShaderCount();
}
