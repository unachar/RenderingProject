#pragma once
#include "ecs.h"
struct PhysicsSystem
{
    void SyncRuntimeBodyTransform(EntityID) {}
    bool GetRuntimeVelocity(EntityID, DirectX::XMFLOAT3&, DirectX::XMFLOAT3&) { return false; }
    void ApplyRuntimeVelocity(EntityID, const DirectX::XMFLOAT3&, const DirectX::XMFLOAT3&) {}
};
