#pragma once
#include "ecs.h"
enum class GpuSceneDirtyFlags : uint32_t
{
    Transform = 1,
    Material = 2,
    Bounds = 4,
};
namespace GpuSceneChanges
{
    inline void Notify(EntityID) {}
    inline void Notify(EntityID, GpuSceneDirtyFlags) {}
}
