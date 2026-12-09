#pragma once

#include "systembase.h"
#include "ecs.h"
#include "scripting/scriptcomponent.h"
#include "scripting/unavm.h"
#include <filesystem>
#include <string>

class ScriptSystem final : public SystemBase
{
  private:
    uint64_t m_LastPlaySession = 0;
    bool m_WasPlaying = false;

  public:
    void Init() override;
    void Uninit() override;
    void Update() override;

    static void OnBeginPlay();
    static void OnStopPlay();

    static uint64_t ComputeSourceHash(const std::string& code);
    static bool EnsureCompiled(EntityID entity, ScriptComponent& component, bool forceRecompile = false);
    static void SyncEditablePropertyEntries(ScriptComponent& component, const Una::CompiledProgram& program);

    static bool IsUnaScriptPath(const std::filesystem::path& path);
    static bool LoadSourceFromFile(const std::filesystem::path& path, std::string& outCode, std::string& outError);
    static bool SaveSourceToFile(const std::filesystem::path& path, const std::string& code, std::string& outError);

    static bool RunSelfTests(std::string& outReport);
};
