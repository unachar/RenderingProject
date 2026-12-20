#pragma once

#include "componentmanager.h"
#include "proceduralmath.h"

class ProceduralScene
{
  public:
    static EntityID CreateSolid(AssetHandle material, const PlaneChunkComponent& settings);
    static std::string SolidStatus(EntityID entity);
    static EntityID GenerateTerrain(const Procedural::TerrainSettings& settings, EntityID target = g_kINVALID_ENTITY);
    enum class PlanetPreviewMode { Off, TerrainCap, AdaptiveAsteroid, PlanetSurfaceWindow, DynamicEarth };
    static void SetPlanetPreviewMode(PlanetPreviewMode mode);
    static PlanetPreviewMode GetPlanetPreviewMode();
    static bool WantsGpuGlobe();
    static float GlobeNavigationScale(XMFLOAT3 position);
    static void ReportGpuGlobe(bool available, bool recorded, const char* statistics = nullptr);
    static void SetPlanetPreviewEnabled(bool enabled);
    // Call after GPU idle and before history captures/restores numeric entity IDs.
    // False means the live generation still exists; leave history unapplied.
    static bool StopPlanetPreviewForHistory();
    static bool IsPlanetPreviewEnabled();
    static const char* PlanetPreviewStatus();
    static void UpdateTerrainChunks();
    // A full shutdown runs only after Engine::Uninit has drained the queue.
    static void ShutdownTerrainChunks(bool fullEngineShutdown = false);
    static const PlaneChunkComponent* GetActivePlaneChunks(EntityID entity);
    static bool HasResidentPlaneChunks();
    static void UpdateMotion(float deltaTime);
    static void ResetMotion(EntityID entity);
    static bool GetLiveUpdate();
    static void SetLiveUpdate(bool enabled);
    static bool SavePreset(const char* path, const Procedural::TerrainSettings& settings);
    static bool LoadPreset(const char* path, Procedural::TerrainSettings& settings);
};
