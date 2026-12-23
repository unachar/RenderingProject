// Deterministic replacements for the engine services that UNA scripts call.
#include "pch.h"
#include "scripting/unagameservices.h"
#include "science/matter/mattersimulation.h"

namespace Una::GameServices
{
    namespace
    {
        int32_t s_Frame = 0;
        uint32_t s_Seed = 1;
        RaycastHit s_Hit;
        XMFLOAT3 s_Gravity{0, -9.81f, 0};
    }
    void ResetPlaySession() { s_Frame = 0; }
    void AdvanceFrame(float) { ++s_Frame; }
    int32_t GetFrameCount() { return s_Frame; }
    float GetRealtimeSinceStartup() { return static_cast<float>(s_Frame) / 60.0f; }
    float RandomValue()
    {
        s_Seed = s_Seed * 1664525u + 1013904223u;
        return static_cast<float>(s_Seed >> 8) / 16777216.0f;
    }
    float RandomRange(float a, float b) { return a + (b - a) * RandomValue(); }
    int32_t RandomRangeInt(int32_t a, int32_t b)
    {
        return b > a ? a + static_cast<int32_t>(RandomValue() * static_cast<float>(b - a)) : a;
    }
    XMFLOAT3 RandomInsideUnitSphere() { return {}; }
    XMFLOAT3 RandomOnUnitSphere() { return {0, 1, 0}; }
    XMFLOAT2 RandomInsideUnitCircle() { return {}; }
    void SetRandomSeed(int32_t seed) { s_Seed = static_cast<uint32_t>(seed); }
    void DestroyEntityAfter(EntityID, float) {}
    std::vector<EntityID> GetChildren(EntityID) { return {}; }
    int32_t GetChildCount(EntityID) { return 0; }
    EntityID GetChild(EntityID, int32_t) { return g_kINVALID_ENTITY; }
    EntityID FindChildByName(EntityID, const std::string&) { return g_kINVALID_ENTITY; }
    bool Raycast(const XMFLOAT3&, const XMFLOAT3&, float, uint32_t, EntityID, RaycastHit&) { return false; }
    const RaycastHit& GetLastRaycastHit() { return s_Hit; }
    EntityID OverlapSphereNearest(const XMFLOAT3&, float, uint32_t, EntityID) { return g_kINVALID_ENTITY; }
    XMFLOAT3 GetGravity() { return s_Gravity; }
    void SetGravity(const XMFLOAT3& gravity) { s_Gravity = gravity; }
    bool PlayOneShot(const std::string&, float) { return false; }
    bool PlayMusic(const std::string&, bool) { return false; }
    void StopMusic() {}
    void SetMusicVolume(float) {}
    void StopAllAudio() {}
}

namespace Science
{
    const MatterSample* MatterSimulation::Sample(uint32_t) { return nullptr; }
}
