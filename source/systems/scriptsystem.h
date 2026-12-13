#pragma once

#include "systembase.h"
#include "ecs.h"
#include "scripting/scriptcomponent.h"
#include "scripting/unavm.h"
#include "unascriptbatch.h"
#include <chrono>
#include <filesystem>
#include <string>
#include <unordered_map>

class ScriptSystem final : public SystemBase
{
  private:
    uint64_t m_LastPlaySession = 0;
    bool m_WasPlaying = false;

    // Visual Studio など外部エディターで .una が保存されたことを検出するための更新時刻（パスごと）
    Una::ScriptUpdateBatch::WriteTimes m_ScriptAssetWriteTimes;
    std::chrono::steady_clock::time_point m_NextScriptAssetPollTime{};

    void ReloadChangedScriptAssets(Una::ScriptUpdateBatch& batch);
    static bool EnsureCompiledInBatch(EntityID entity, ScriptComponent& component, Una::ScriptUpdateBatch& batch,
                                      bool forceRecompile, const Una::ScriptUpdateBatch::Source* changed = nullptr);
    // 物理の接触イベントを、両側のエンティティのスクリプト（OnCollisionEnter など）へ渡す
    void DispatchContactEvents();
    // 物理の固定ステップの直前に、全スクリプトの OnFixedUpdate を呼ぶ
    static void InvokeFixedUpdate(float fixedDeltaTime);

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
    static bool IsUnaBlueprintPath(const std::filesystem::path& path);
    // .una と .unabp のどちらか（スクリプトコンポーネントに割り当てられるファイル）
    static bool IsScriptAssetPath(const std::filesystem::path& path);
    static bool LoadSourceFromFile(const std::filesystem::path& path, std::string& outCode, std::string& outError);
    static bool SaveSourceToFile(const std::filesystem::path& path, const std::string& code, std::string& outError);

    static bool RunSelfTests(std::string& outReport);
};
