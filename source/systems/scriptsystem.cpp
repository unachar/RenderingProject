#include "pch.h"
#include "scriptsystem.h"
#include "componentmanager.h"
#include "projectmanager.h"
#include "world.h"
#include "physicssystem.h"
#include "systemmanager.h"
#include "scripting/unablueprint.h"
#include <atomic>
#include <chrono>
#include <cctype>
#include <fstream>
#include <sstream>

namespace
{
    Una::SerializedPropertyValue MakeDefaultSerializedProperty(const Una::EditablePropertyInfo& info)
    {
        Una::SerializedPropertyValue entry{};
        entry.Name = info.Name;
        entry.Type = info.Type;
        entry.BoolValue = info.DefaultValue.BoolValue;
        entry.IntValue = info.DefaultValue.IntValue;
        entry.EntityValue = info.DefaultValue.EntityValue;
        entry.VectorValue = {info.DefaultValue.VectorValue[0], info.DefaultValue.VectorValue[1],
                             info.DefaultValue.VectorValue[2], info.DefaultValue.VectorValue[3]};
        entry.StringValue = info.DefaultString;
        return entry;
    }

    // Script callbacks can remove the current component or move it to a different dense slot.
    // Hold the runtime by value across VM calls; never use a borrowed component after a call.
    std::shared_ptr<Una::ScriptRuntimeInstance> RetainRuntime(ScriptComponent& component)
    {
        if (!component.Runtime)
            component.Runtime = std::make_shared<Una::ScriptRuntimeInstance>();
        return component.Runtime;
    }

    bool StillAttached(const Registry::EntityRef& owner, const Una::ScriptRuntimeInstance& runtime)
    {
        return Registry::IsCurrent(owner) && ComponentManager::HasComponent<ScriptComponent>(owner.Id) &&
               ComponentManager::GetComponentUnchecked<ScriptComponent>(owner.Id).Runtime.get() == &runtime;
    }

    // 物理のコールバックを受け取れる状態（再生中に OnStart 済みで、エラーで止まっていない）のスクリプトを返す
    std::shared_ptr<Una::ScriptRuntimeInstance> FindCallbackReadyRuntime(EntityID entity)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ScriptComponent>(entity))
        {
            return nullptr;
        }
        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        if (!script.Enabled || !script.Runtime)
        {
            return nullptr;
        }
        Una::ScriptRuntimeInstance& runtime = *script.Runtime;
        if (!runtime.Started || runtime.HasCompileError || runtime.HasRuntimeError)
        {
            return nullptr;
        }
        return script.Runtime;
    }

    Una::ContactCallback ToContactCallback(const PhysicsContactEvent& contactEvent)
    {
        switch (contactEvent.Phase)
        {
            case PhysicsContactPhase::Enter:
                return contactEvent.IsTrigger ? Una::ContactCallback::TriggerEnter
                                              : Una::ContactCallback::CollisionEnter;
            case PhysicsContactPhase::Stay:
                return contactEvent.IsTrigger ? Una::ContactCallback::TriggerStay : Una::ContactCallback::CollisionStay;
            case PhysicsContactPhase::Exit:
            default:
                return contactEvent.IsTrigger ? Una::ContactCallback::TriggerExit : Una::ContactCallback::CollisionExit;
        }
    }
}

void ScriptSystem::Init()
{
    m_ScriptAssetWriteTimes.clear();
    m_NextScriptAssetPollTime = {};
    m_LastPlaySession = 0;
    m_WasPlaying = false;
    Una::VirtualMachine::ResetPlaySession();
    if (PhysicsSystem* physics = SystemManager::GetSystem<PhysicsSystem>())
    {
        physics->SetFixedUpdateListener(&ScriptSystem::InvokeFixedUpdate);
    }
}

void ScriptSystem::Uninit()
{
    if (PhysicsSystem* physics = SystemManager::GetSystem<PhysicsSystem>())
    {
        physics->SetFixedUpdateListener(nullptr);
    }
    OnStopPlay();
}

void ScriptSystem::InvokeFixedUpdate(float fixedDeltaTime)
{
    if (!ProjectManager::IsPlaying() || !ProjectManager::IsSimulationRunning())
    {
        return;
    }
    // スクリプトがエンティティを作る・消すこともあるので、一覧を写してから回す
    const std::vector<EntityID> entities = ComponentManager::GetDenseEntities<ScriptComponent>();
    for (EntityID entity : entities)
    {
        if (const auto runtime = FindCallbackReadyRuntime(entity))
        {
            Una::VirtualMachine::InvokeOnFixedUpdate(*runtime, entity, fixedDeltaTime);
        }
    }
}

void ScriptSystem::DispatchContactEvents()
{
    PhysicsSystem* physics = SystemManager::GetSystem<PhysicsSystem>();
    if (!physics)
    {
        return;
    }
    // No callback can attach another script until at least one receiver exists.
    if (ComponentManager::GetDenseEntities<ScriptComponent>().empty())
    {
        physics->DiscardContactEvents();
        return;
    }
    std::vector<PhysicsContactEvent> events;
    physics->TakeContactEvents(events);
    for (const PhysicsContactEvent& contactEvent : events)
    {
        const Una::ContactCallback callback = ToContactCallback(contactEvent);
        // 法線は「B から A」なので、A にはそのまま、B には反転して渡す（どちらも自分を押し出す向き）
        if (const auto runtime = FindCallbackReadyRuntime(contactEvent.EntityA))
        {
            Una::VirtualMachine::InvokeContactCallback(*runtime, contactEvent.EntityA, callback, contactEvent.EntityB,
                                                       contactEvent.Point, contactEvent.Normal);
        }
        if (const auto runtime = FindCallbackReadyRuntime(contactEvent.EntityB))
        {
            const XMFLOAT3 flipped = {-contactEvent.Normal.x, -contactEvent.Normal.y, -contactEvent.Normal.z};
            Una::VirtualMachine::InvokeContactCallback(*runtime, contactEvent.EntityB, callback, contactEvent.EntityA,
                                                       contactEvent.Point, flipped);
        }
    }
}

void ScriptSystem::OnBeginPlay()
{
    Una::VirtualMachine::ResetPlaySession();
    ComponentManager::ForEachComponent<ScriptComponent>([](EntityID, ScriptComponent& script) {
        if (script.Runtime)
        {
            script.Runtime->Started = false;
            script.Runtime->GlobalsInitialized = false;
            script.Runtime->HasRuntimeError = false;
            script.Runtime->RuntimeErrorMessage.clear();
        }
    });
}

void ScriptSystem::OnStopPlay()
{
    const std::vector<EntityID> scriptEntities = ComponentManager::GetDenseEntities<ScriptComponent>();
    for (EntityID entity : scriptEntities)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ScriptComponent>(entity))
        {
            continue;
        }
        const auto runtime = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity).Runtime;
        if (runtime && runtime->Started)
        {
            Una::VirtualMachine::InvokeOnDestroy(*runtime, entity);
            runtime->Started = false;
            runtime->GlobalsInitialized = false;
            runtime->HasRuntimeError = false;
            runtime->RuntimeErrorMessage.clear();
        }
    }
    Una::VirtualMachine::DestroyRuntimeSpawnedEntities();
    Una::VirtualMachine::ResetPlaySession();
}

uint64_t ScriptSystem::ComputeSourceHash(const std::string& code)
{
    return Una::ScriptUpdateBatch::HashSource(code);
}

namespace
{
    bool LoadSynchronizedSource(const std::string& path, std::string& code)
    {
        std::string error;
        return ScriptSystem::LoadSourceFromFile(std::filesystem::u8path(path), code, error);
    }

    // Editor entry points can write generated code without bumping Revision, so only the game
    // update loop uses this shortcut. Explicit EnsureCompiled calls still verify the actual bytes.
    bool IsCurrentForUpdate(const ScriptComponent& script)
    {
        const auto& runtime = script.Runtime;
        return runtime && runtime->CompiledRevision == script.Revision &&
               runtime->CompiledAssetPath == script.AssetPath && (runtime->Program || runtime->HasCompileError);
    }
}

void ScriptSystem::SyncEditablePropertyEntries(ScriptComponent& component, const Una::CompiledProgram& program)
{
    std::vector<Una::SerializedPropertyValue> updated;
    updated.reserve(program.EditableProperties.size());

    for (const auto& prop : program.EditableProperties)
    {
        bool foundExisting = false;
        for (const auto& existing : component.Properties)
        {
            if (existing.Name == prop.Name && existing.Type == prop.Type)
            {
                updated.push_back(existing);
                foundExisting = true;
                break;
            }
        }
        if (!foundExisting)
        {
            updated.push_back(MakeDefaultSerializedProperty(prop));
        }
    }

    component.Properties = std::move(updated);
}

bool ScriptSystem::EnsureCompiled(EntityID entity, ScriptComponent& component, bool forceRecompile)
{
    Una::ScriptUpdateBatch batch;
    return EnsureCompiledInBatch(entity, component, batch, forceRecompile);
}

bool ScriptSystem::EnsureCompiledInBatch(EntityID entity, ScriptComponent& component, Una::ScriptUpdateBatch& batch,
                                         bool forceRecompile, const Una::ScriptUpdateBatch::Source* changed)
{
    const auto retained = RetainRuntime(component);
    Una::ScriptRuntimeInstance& runtime = *retained;

    if (!changed && component.SyncWithAsset && !component.AssetPath.empty() &&
        (forceRecompile || runtime.CompiledSourceHash == 0))
        changed = batch.ReadOnce(component.AssetPath, LoadSynchronizedSource);

    const uint64_t currentHash = changed ? changed->Hash : ComputeSourceHash(component.SourceCode);
    runtime.CompiledRevision = component.Revision;
    if (!forceRecompile && runtime.CompiledSourceHash == currentHash && runtime.CompiledAssetPath == component.AssetPath &&
        (runtime.Program != nullptr || runtime.HasCompileError))
        return !runtime.HasCompileError;

    if (changed)
        component.SourceCode = changed->Code;

    const auto compileBegin = std::chrono::steady_clock::now();
    const auto& result = batch.CompileOnce(component.SourceCode, currentHash);
    const auto compiled = result.Program;
    runtime.CompileDiagnostics = result.Diagnostics;
    const bool success = compiled != nullptr;
    const auto compileEnd = std::chrono::steady_clock::now();

    runtime.LastCompileMilliseconds = std::chrono::duration<double, std::milli>(compileEnd - compileBegin).count();
    const bool preserve = ProjectManager::IsPlaying() && runtime.Started && runtime.Program &&
                          runtime.GlobalsInitialized && runtime.CompiledAssetPath == component.AssetPath;
    runtime.CompiledSourceHash = currentHash;
    runtime.CompiledAssetPath = component.AssetPath;
    runtime.HasCompileError = !success;
    if (!success && preserve)
    {
        // Keep the last valid values for the next successful edit. Execution stays disabled.
        return false;
    }
    runtime.HasRuntimeError = false;
    runtime.RuntimeErrorMessage.clear();
    runtime.Started = false;
    runtime.GlobalsInitialized = false;

    if (!success)
    {
        runtime.Program.reset();
        return false;
    }

    SyncEditablePropertyEntries(component, *compiled);
    // __init_globals executes before the VM reads overrides and may relocate the script.
    const auto properties = component.Properties;
    if (!preserve)
    {
        return Una::VirtualMachine::InitializeInstance(runtime, compiled, entity, properties);
    }

    const auto previous = runtime.Program;
    const auto values = std::move(runtime.Globals);
    const auto strings = std::move(runtime.StringPool);
    if (!Una::VirtualMachine::InitializeInstance(runtime, compiled, entity, properties))
    {
        return false;
    }
    for (const auto& dest : compiled->Globals)
    {
        if (dest.IsConst || dest.IsEditable)
        {
            continue;
        }
        for (const auto& src : previous->Globals)
        {
            if (src.Name != dest.Name || src.Type != dest.Type || src.IsConst || src.IsEditable)
            {
                continue;
            }
            auto value = values[src.Slot];
            if (value.Type == Una::ValueType::String)
            {
                const size_t index = static_cast<size_t>(value.IntValue);
                if (index >= strings.size())
                {
                    break;
                }
                value.IntValue = static_cast<int32_t>(runtime.StringPool.size());
                runtime.StringPool.push_back(strings[index]);
            }
            runtime.Globals[dest.Slot] = value;
            break;
        }
    }
    runtime.Started = true;
    return true;
}

void ScriptSystem::ReloadChangedScriptAssets(Una::ScriptUpdateBatch& batch)
{
    const auto now = std::chrono::steady_clock::now();
    if (now < m_NextScriptAssetPollTime)
        return;
    m_NextScriptAssetPollTime = now + std::chrono::milliseconds(500);

    // Snapshot each changed file once, then distribute the same bytes and bytecode to all users.
    const auto probe = [](const std::string& path, std::error_code& error) {
        return std::filesystem::last_write_time(std::filesystem::u8path(path), error);
    };
    const std::vector<EntityID> entities = ComponentManager::GetDenseEntities<ScriptComponent>();
    bool changed = false;
    for (EntityID entity : entities)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ScriptComponent>(entity))
            continue;
        const auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        if (script.SyncWithAsset && !script.AssetPath.empty() &&
            batch.Poll(script.AssetPath, m_ScriptAssetWriteTimes, probe, LoadSynchronizedSource))
            changed = true;
    }

    if (!changed)
        return;
    for (EntityID entity : entities)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<ScriptComponent>(entity))
            continue;
        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        if (!script.SyncWithAsset || script.AssetPath.empty())
            continue;
        if (const auto* source = batch.FindLoaded(script.AssetPath))
            EnsureCompiledInBatch(entity, script, batch, false, source);
    }
}

void ScriptSystem::Update()
{
    Una::ScriptUpdateBatch batch;
    ReloadChangedScriptAssets(batch);

    const bool isPlaying = ProjectManager::IsPlaying();
    if (!isPlaying)
    {
        if (m_WasPlaying)
        {
            OnStopPlay();
            m_WasPlaying = false;
        }
        return;
    }

    const uint64_t currentSession = ProjectManager::GetPlaySession();
    if (!m_WasPlaying || currentSession != m_LastPlaySession)
    {
        m_WasPlaying = true;
        m_LastPlaySession = currentSession;
        OnBeginPlay();
    }

    if (!ProjectManager::IsSimulationRunning())
    {
        // Paused state: keep runtime state intact without stepping OnUpdate
        return;
    }

    const float deltaTime = World::GetDeltaTime();
    Una::VirtualMachine::AdvancePlayTime(deltaTime);

    // Unity と同じく、物理の接触コールバックを Update より先に呼ぶ（前フレームの物理ステップの結果）
    DispatchContactEvents();

    // Copy entity list before iterating so scripts calling CreateEntity / DestroyEntity remain iterator-safe
    const std::vector<EntityID> entities = ComponentManager::GetDenseEntities<ScriptComponent>();
    for (EntityID entity : entities)
    {
        const auto owner = Registry::GetEntityRef(entity);
        if (owner.Id == g_kINVALID_ENTITY || !ComponentManager::HasComponent<ScriptComponent>(entity))
        {
            continue;
        }

        auto& script = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity);
        if (!script.Enabled)
        {
            continue;
        }

        const auto retained = RetainRuntime(script);
        auto& runtime = *retained;
        if (!IsCurrentForUpdate(script) &&
            (!EnsureCompiledInBatch(entity, script, batch, false) || !StillAttached(owner, runtime)))
        {
            continue;
        }
        if (runtime.HasCompileError || runtime.HasRuntimeError)
        {
            continue;
        }

        if (!runtime.GlobalsInitialized)
        {
            const auto properties = ComponentManager::GetComponentUnchecked<ScriptComponent>(entity).Properties;
            if (!Una::VirtualMachine::InitializeInstance(runtime, runtime.Program, entity, properties) ||
                !StillAttached(owner, runtime))
            {
                continue;
            }
        }

        if (!runtime.Started &&
            (!Una::VirtualMachine::InvokeOnStart(runtime, entity) || !StillAttached(owner, runtime)))
        {
            continue;
        }

        Una::VirtualMachine::InvokeOnUpdate(runtime, entity, deltaTime);
    }
}

bool ScriptSystem::IsUnaScriptPath(const std::filesystem::path& path)
{
    std::string ext = path.extension().string();
    for (char& ch : ext)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext == ".una";
}

bool ScriptSystem::IsUnaBlueprintPath(const std::filesystem::path& path)
{
    return Una::Blueprint::IsBlueprintPath(path);
}

bool ScriptSystem::IsScriptAssetPath(const std::filesystem::path& path)
{
    return IsUnaScriptPath(path) || IsUnaBlueprintPath(path);
}

// ブループリント（.unabp）は読み込むたびに UNA ソースへ変換する
static bool LoadBlueprintSource(const std::filesystem::path& path, std::string& outCode, std::string& outError)
{
    Una::Blueprint::Asset asset;
    if (!Una::Blueprint::LoadFromFile(path, asset, outError))
    {
        return false;
    }
    Una::Blueprint::GeneratedSource generated = Una::Blueprint::GenerateSource(asset);
    if (generated.HasErrors())
    {
        for (const auto& diagnostic : generated.Diagnostics)
        {
            if (!diagnostic.IsWarning)
            {
                outError = "UNA Blueprint のエラー: " + diagnostic.Message;
                break;
            }
        }
        return false;
    }
    outCode = std::move(generated.Code);
    return true;
}

bool ScriptSystem::LoadSourceFromFile(const std::filesystem::path& path, std::string& outCode, std::string& outError)
{
    outError.clear();
    if (IsUnaBlueprintPath(path))
    {
        return LoadBlueprintSource(path, outCode, outError);
    }
    std::ifstream file(path, std::ios::binary);
    if (!file.is_open())
    {
        outError = "UNA スクリプトファイルを開けません: " + path.generic_string();
        return false;
    }

    std::ostringstream buffer;
    buffer << file.rdbuf();
    outCode = buffer.str();

    // Strip UTF-8 BOM if present, and normalize CRLF -> LF for ImGui multiline editing
    if (outCode.size() >= 3 && static_cast<unsigned char>(outCode[0]) == 0xEF &&
        static_cast<unsigned char>(outCode[1]) == 0xBB && static_cast<unsigned char>(outCode[2]) == 0xBF)
    {
        outCode.erase(0, 3);
    }

    std::string normalized;
    normalized.reserve(outCode.size());
    for (size_t i = 0; i < outCode.size(); ++i)
    {
        if (outCode[i] == '\r')
        {
            continue;
        }
        normalized.push_back(outCode[i]);
    }
    outCode = std::move(normalized);
    return true;
}

bool ScriptSystem::SaveSourceToFile(const std::filesystem::path& path, const std::string& code, std::string& outError)
{
    outError.clear();
    if (IsUnaBlueprintPath(path))
    {
        // .unabp はブループリントエディターだけが書き込む（生成コードで上書きしない）
        outError = "ブループリント (.unabp) はブループリントエディターで編集してください";
        return false;
    }
    std::error_code pathError;
    const auto target = std::filesystem::absolute(path, pathError);
    if (pathError || target.filename().empty())
    {
        outError = "UNA スクリプトの保存先が不正です";
        return false;
    }
    const auto directory = target.parent_path();
    std::filesystem::create_directories(directory, pathError);
    if (pathError)
    {
        outError = "UNA スクリプトの保存先フォルダを作成できません";
        return false;
    }

    // Use a private staging file on the same volume. CREATE_NEW never truncates another writer's file.
    static std::atomic<uint64_t> nextTemporary{0};
    const auto prefix = L".una-save-" + std::to_wstring(GetCurrentProcessId()) + L"-";
    std::filesystem::path temporary;
    HANDLE file = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < 16; ++attempt)
    {
        temporary = directory / (prefix + std::to_wstring(nextTemporary.fetch_add(1, std::memory_order_relaxed)) +
                                 L".tmp");
        file = CreateFileW(temporary.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE)
        {
            break;
        }
        if (GetLastError() != ERROR_FILE_EXISTS)
        {
            break;
        }
    }
    if (file == INVALID_HANDLE_VALUE)
    {
        outError = "UNA スクリプトの一時ファイルを作成できません";
        return false;
    }

    bool written = true;
    constexpr size_t chunkBytes = 1u << 20;
    for (size_t offset = 0; offset < code.size();)
    {
        const auto count = static_cast<DWORD>((std::min)(chunkBytes, code.size() - offset));
        DWORD bytesWritten = 0;
        if (!WriteFile(file, code.data() + offset, count, &bytesWritten, nullptr) || bytesWritten != count)
        {
            written = false;
            break;
        }
        offset += count;
    }
    const bool flushed = written && FlushFileBuffers(file);
    const bool closed = CloseHandle(file);
    if (!flushed || !closed)
    {
        DeleteFileW(temporary.c_str());
        outError = "UNA スクリプトへの書き込みに失敗しました。元のファイルは置き換えていません";
        return false;
    }
    if (!MoveFileExW(temporary.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    {
        DeleteFileW(temporary.c_str());
        outError = "UNA スクリプトを保存できません。保存先が使用中か、書き込み権限がありません";
        return false;
    }
    return true;
}

bool ScriptSystem::RunSelfTests(std::string& outReport)
{
    std::ostringstream report;
    bool allPassed = true;

    auto check = [&](bool condition, const char* label) {
        if (condition)
        {
            report << "[PASS] " << label << "\n";
        }
        else
        {
            report << "[FAIL] " << label << "\n";
            allPassed = false;
        }
    };

    // Test 1: C++ grammar, functions, loops, vectors, @editable extraction, and Verse-style GetComponent
    const std::string testCode = "@editable(0.0f, 100.0f)\n"
                                 "float Speed = 10.0f;\n"
                                 "public float3 Offset = float3(1.0f, 2.0f, 3.0f);\n"
                                 "int m_Counter = 0;\n"
                                 "\n"
                                 "float ComputeStep(float dt, int count)\n"
                                 "{\n"
                                 "    float sum = 0.0f;\n"
                                 "    for (int i = 0; i < count; ++i)\n"
                                 "    {\n"
                                 "        sum += dt * float(i + 1);\n"
                                 "    }\n"
                                 "    return sum;\n"
                                 "}\n"
                                 "\n"
                                 "void OnStart()\n"
                                 "{\n"
                                 "    m_Counter = 5;\n"
                                 "    if (auto tr = GetComponent<Transform>())\n"
                                 "    {\n"
                                 "        tr.Position = Offset;\n"
                                 "    }\n"
                                 "    if (auto missingLight = GetComponent<Light>())\n"
                                 "    {\n"
                                 "        missingLight.Intensity = 99.0f;\n"
                                 "    }\n"
                                 "}\n"
                                 "\n"
                                 "void OnUpdate(float dt)\n"
                                 "{\n"
                                 "    float delta = ComputeStep(dt, 3);\n"
                                 "    transform.Position.y += Speed * delta;\n"
                                 "    m_Counter++;\n"
                                 "}\n";

    auto compiled = std::make_shared<Una::CompiledProgram>();
    std::vector<Una::Diagnostic> diagnostics;
    const bool compiledOk = Una::Compiler::Compile(testCode, *compiled, diagnostics);
    check(compiledOk && diagnostics.empty(), "Compile C++ + Verse optional GetComponent + @editable");
    check(compiled->EditableProperties.size() == 2, "Extract @editable and public properties");

    if (compiledOk)
    {
        Entity testEntity = World::CreateEntity();
        testEntity.Add<NameComponent>().Add<TransformComponent>();
        testEntity.SetName("__UnaSelfTestEntity");

        Una::ScriptRuntimeInstance instance{};
        std::vector<Una::SerializedPropertyValue> overrides;
        Una::SerializedPropertyValue speedOverride{};
        speedOverride.Name = "Speed";
        speedOverride.Type = Una::ValueType::Float;
        speedOverride.VectorValue.x = 20.0f;
        overrides.push_back(speedOverride);

        const bool initOk = Una::VirtualMachine::InitializeInstance(instance, compiled, testEntity.GetID(), overrides);
        check(initOk, "VM InitializeInstance & property override injection");

        const bool startOk = Una::VirtualMachine::InvokeOnStart(instance, testEntity.GetID());
        check(startOk && !instance.HasRuntimeError, "VM InvokeOnStart with optional missing component skipped safely");

        const auto& trAfterStart = testEntity.Get<TransformComponent>();
        check(std::fabs(trAfterStart.Position.x - 1.0f) < 0.001f &&
                  std::fabs(trAfterStart.Position.y - 2.0f) < 0.001f &&
                  std::fabs(trAfterStart.Position.z - 3.0f) < 0.001f,
              "GetComponent<Transform>() position write");

        const bool updateOk = Una::VirtualMachine::InvokeOnUpdate(instance, testEntity.GetID(), 0.5f);
        // ComputeStep(0.5, 3) = 0.5*(1 + 2 + 3) = 3.0; Position.y = 2.0 + 20.0 * 3.0 = 62.0
        const auto& trAfterUpdate = testEntity.Get<TransformComponent>();
        check(updateOk && std::fabs(trAfterUpdate.Position.y - 62.0f) < 0.01f,
              "VM InvokeOnUpdate direct component vector element += mutation");

        // Test IntelliSense receiver inference
        const std::string completionProbe = "void OnUpdate(float dt) { if (auto rb = GetComponent<Physics>()) { rb.";
        Una::ValueType inferredType = Una::ValueType::Void;
        const bool inferredOk =
            Una::Compiler::InferReceiverTypeBeforeDot(completionProbe, completionProbe.size() - 1, inferredType);
        check(inferredOk && inferredType == Una::ValueType::Physics,
              "IntelliSense InferReceiverTypeBeforeDot for `auto rb = GetComponent<Physics>()`");

        World::DestroyEntity(testEntity);
    }

    // Test 2: All built-in templates compile cleanly without errors
    for (const auto& tmpl : Una::ApiCatalog::GetTemplates())
    {
        Una::CompiledProgram tmplProg{};
        std::vector<Una::Diagnostic> tmplDiags;
        const bool ok = Una::Compiler::Compile(tmpl.Code, tmplProg, tmplDiags);
        check(ok && tmplDiags.empty(), ("Template compile: " + tmpl.Title).c_str());
    }

    // Test 3: C++ class wrapper, cross-entity FindEntity + Light GetComponent, Play/Update/Stop restoration
    {
        Entity targetLightEnt = World::CreateEntity();
        targetLightEnt.Add<NameComponent>().Add<TransformComponent>().Add<LightComponent>();
        targetLightEnt.SetName("__UnaTargetLight");
        targetLightEnt.Get<LightComponent>().Intensity = 1.5f;

        Entity actorEnt = World::CreateEntity();
        actorEnt.Add<NameComponent>().Add<TransformComponent>().Add<ScriptComponent>();
        actorEnt.SetName("__UnaActor");
        actorEnt.Get<TransformComponent>().Position = {10.0f, 0.0f, 0.0f};

        auto& scriptComp = actorEnt.Get<ScriptComponent>();
        scriptComp.SourceCode = "class LampController\n"
                                "{\n"
                                "public:\n"
                                "    float TargetIntensity = 8.0f;\n"
                                "\n"
                                "    void OnStart()\n"
                                "    {\n"
                                "        Entity spawned = World::CreateEntity(\"__UnaTempSpawned\");\n"
                                "        Entity recycling = World::CreateEntity(\"__UnaRecycledSpawn\");\n"
                                "        Entity lamp = World::FindEntity(\"__UnaTargetLight\");\n"
                                "        if (lamp.IsValid())\n"
                                "        {\n"
                                "            if (auto lt = lamp.GetComponent<Light>())\n"
                                "            {\n"
                                "                lt.Intensity = TargetIntensity;\n"
                                "            }\n"
                                "        }\n"
                                "    }\n"
                                "\n"
                                "    void OnUpdate(float dt)\n"
                                "    {\n"
                                "        transform.Translate(float3(4.0f * dt, 0.0f, 0.0f));\n"
                                "    }\n"
                                "};\n";

        ScriptSystem scriptSys{};
        scriptSys.Init();

        ProjectManager::Play();
        scriptSys.Update(); // Frame 1: runs OnStart + OnUpdate

        const EntityID spawnedDuringPlay = World::FindEntityByName("__UnaTempSpawned");
        check(spawnedDuringPlay != g_kINVALID_ENTITY && Registry::IsAlive(spawnedDuringPlay),
              "World::CreateEntity spawns entity during Play");
        check(std::fabs(targetLightEnt.Get<LightComponent>().Intensity - 8.0f) < 0.01f,
              "Cross-entity World::FindEntity + entity.GetComponent<Light>() mutation");
        check(actorEnt.Get<TransformComponent>().Position.x > 10.0f,
              "Play mode ScriptComponent moves attached entity Transform");

        // A restore can reuse the exact numeric ID without restoring the VM's ownership.
        const EntityID recycled = World::FindEntityByName("__UnaRecycledSpawn");
        World::DestroyEntity(Entity(recycled));
        const bool restored = Registry::RestoreEntity(recycled);
        const auto replacement = Registry::GetEntityRef(recycled);

        ProjectManager::Stop();
        check(!Registry::IsAlive(spawnedDuringPlay), "ProjectManager::Stop cleans up runtime-spawned entities");
        check(restored && Registry::IsCurrent(replacement), "Stop preserves a restored spawn ID's new owner");
        if (restored && Registry::IsCurrent(replacement))
            World::DestroyEntity(Entity(recycled));
        check(std::fabs(actorEnt.Get<TransformComponent>().Position.x - 10.0f) < 0.001f,
              "ProjectManager::Stop restores pre-Play entity Transform");
        check(std::fabs(targetLightEnt.Get<LightComponent>().Intensity - 1.5f) < 0.001f,
              "ProjectManager::Stop restores pre-Play Light intensity");

        World::DestroyEntity(actorEnt);
        World::DestroyEntity(targetLightEnt);
    }

    // Test 4: Infinite loop protection halts script safely without freezing engine
    {
        Una::CompiledProgram infProg{};
        std::vector<Una::Diagnostic> infDiags;
        const bool infCompiled = Una::Compiler::Compile("void OnStart() { while (true) {} }", infProg, infDiags);
        check(infCompiled, "Compile infinite loop guard test");
        if (infCompiled)
        {
            Entity guardEnt = World::CreateEntity();
            guardEnt.Add<NameComponent>().Add<TransformComponent>();
            Una::ScriptRuntimeInstance guardInst{};
            Una::VirtualMachine::InitializeInstance(guardInst, std::make_shared<Una::CompiledProgram>(infProg),
                                                    guardEnt.GetID(), {});
            const bool halted = !Una::VirtualMachine::InvokeOnStart(guardInst, guardEnt.GetID());
            check(halted && guardInst.HasRuntimeError, "VM instruction budget safely halts infinite loop");
            World::DestroyEntity(guardEnt);
        }
    }

    // Test 5: identical instances share immutable bytecode, never mutable globals or error state.
    {
        Entity entity = World::CreateEntity();
        ScriptComponent first, second;
        first.SourceCode = second.SourceCode = "int Health = 10; void OnStart() { Health = 5; }";
        Una::ScriptUpdateBatch batch;
        const bool ready = EnsureCompiledInBatch(entity.GetID(), first, batch, false) &&
                           EnsureCompiledInBatch(entity.GetID(), second, batch, false);
        check(ready && first.Runtime != second.Runtime && first.Runtime->Program == second.Runtime->Program,
              "Shared script program, separate runtime instances");
        if (ready && !first.Runtime->Globals.empty() && !second.Runtime->Globals.empty())
        {
            Una::VirtualMachine::InvokeOnStart(*first.Runtime, entity.GetID());
            check(first.Runtime->Globals.front().IntValue == 5 && second.Runtime->Globals.front().IntValue == 10,
                  "One script's state cannot leak to another");
            ++first.Revision;
            check(!IsCurrentForUpdate(first) && IsCurrentForUpdate(second), "Source revision invalidates only its owner");
            first.SourceCode = "void OnStart( {";
            check(!EnsureCompiledInBatch(entity.GetID(), first, batch, false) && first.Runtime->HasCompileError &&
                      !second.Runtime->HasCompileError && second.Runtime->Program,
                  "A compile failure is isolated to the invalid script");
            first.SourceCode = "int Health = 20;";
            check(EnsureCompiled(entity.GetID(), first, false) && !first.Runtime->HasCompileError,
                  "Explicit editor recompile handles same-revision edits");
        }
        else
            check(false, "Script global initialization for program sharing test");
        World::DestroyEntity(entity);
    }

    outReport = report.str();
    return allPassed;
}
