// Isolated x64 regression: link scriptsystem.cpp, ecs.cpp, componentmanager.cpp and this file.
// Use Release includes, /O2 /Gy /Gw /fsanitize=address /Z7, user32.lib /OPT:REF /NODEFAULTLIB:DirectXTex.lib.
// Stub only external systems and VM entry points. The ECS, dense moves and script dispatch are real.
#include "pch.h"
#include "world.h"
#include "scriptsystem.h"
#include "physicssystem.h"
#include "systemmanager.h"
#include "projectmanager.h"
#include "scripting/unablueprint.h"

namespace
{
    enum class Action { Initialize, Relocate, Start, Replace, Reuse, Update, Stop, Fixed, ContactA, ContactB };
    Action action;
    unsigned starts, updates, stops;
    EntityID victim;
    EntityID pendingContact = g_kINVALID_ENTITY;
    std::weak_ptr<Una::ScriptRuntimeInstance> observed;

    void Check(bool ok, const char* message)
    {
        if (!ok)
        {
            std::fprintf(stderr, "FAIL: %s\n", message);
            std::exit(1);
        }
    }

    ScriptComponent& Script(EntityID id)
    {
        return ComponentManager::GetComponentUnchecked<ScriptComponent>(id);
    }

    EntityID Add()
    {
        const auto id = Registry::CreateEntity();
        Registry::AddComponent(id, ComponentType::SCRIPT);
        auto& script = Script(id);
        script.Runtime = std::make_shared<Una::ScriptRuntimeInstance>();
        script.Runtime->Program = std::make_shared<Una::CompiledProgram>();
        script.Runtime->CompiledRevision = script.Revision;
        script.Properties.resize(1);
        script.Properties.front().IntValue = 42;
        return id;
    }

    void Remove(EntityID id)
    {
        Registry::DestroyEntity(id);
        Check(!observed.expired(), "runtime lost its last owner inside a callback");
    }
}

float World::GetDeltaTime() { return 0.016f; }
void World::UnregisterName(EntityID) {}
void World::RegisterName(EntityID, const std::string&) {}
EntityID World::FindEntityByName(const std::string&) { return g_kINVALID_ENTITY; }
void ProjectManager::Stop() { s_State = ProjectPlayState::Edit; }
const std::vector<Una::ScriptTemplate>& Una::ApiCatalog::GetTemplates() { std::abort(); }
bool Una::Compiler::InferReceiverTypeBeforeDot(const std::string&, size_t, ValueType&) { std::abort(); }
void ProjectManager::Play() { s_State = ProjectPlayState::Playing; ++s_PlaySession; }
bool SystemManager::Init()
{
    static PhysicsSystem physics;
    m_SystemMap[std::type_index(typeid(PhysicsSystem))] = &physics;
    ++m_InitGeneration;
    return true;
}
void PhysicsSystem::Init() {}
void PhysicsSystem::Uninit() {}
void PhysicsSystem::Update() { m_FixedUpdateListener(0.016f); }
void PhysicsSystem::TakeContactEvents(std::vector<PhysicsContactEvent>& events)
{
    if (pendingContact == g_kINVALID_ENTITY)
        return;
    auto& event = events.emplace_back();
    (action == Action::ContactA ? event.EntityA : event.EntityB) = pendingContact;
    pendingContact = g_kINVALID_ENTITY;
}
std::string Una::ApiCatalog::MakeDefaultScriptCode() { return {}; }
bool Una::Compiler::Compile(const std::string&, CompiledProgram&, std::vector<Diagnostic>&) { return true; }
bool Una::Blueprint::IsBlueprintPath(const std::filesystem::path&) { return false; }
bool Una::Blueprint::LoadFromFile(const std::filesystem::path&, Asset&, std::string&) { return false; }
bool Una::Blueprint::GeneratedSource::HasErrors() const { return false; }
Una::Blueprint::GeneratedSource Una::Blueprint::GenerateSource(const Asset&) { return {}; }
void Una::VirtualMachine::AdvancePlayTime(float) {}
void Una::VirtualMachine::ResetPlaySession() {}
void Una::VirtualMachine::DestroyRuntimeSpawnedEntities() {}
bool Una::VirtualMachine::InvokeOnFixedUpdate(ScriptRuntimeInstance&, EntityID id, float)
{
    Remove(id);
    return true;
}
bool Una::VirtualMachine::InvokeContactCallback(ScriptRuntimeInstance&, EntityID id, ContactCallback,
                                                EntityID, const XMFLOAT3&, const XMFLOAT3&)
{
    Remove(id);
    return true;
}

bool Una::VirtualMachine::InitializeInstance(ScriptRuntimeInstance& runtime, const std::shared_ptr<CompiledProgram>& program,
                                             EntityID id, const std::vector<SerializedPropertyValue>& properties)
{
    runtime.Program = program;
    if (action == Action::Initialize)
    {
        Remove(id);
    }
    if (action == Action::Relocate)
    {
        Registry::DestroyEntity(victim); // swap the running script into the now vacant dense slot
        Check(properties.size() == 1 && properties.front().IntValue == 42, "lost property snapshot");
    }
    runtime.GlobalsInitialized = true;
    return true;
}

bool Una::VirtualMachine::InvokeOnStart(ScriptRuntimeInstance& runtime, EntityID id)
{
    ++starts;
    runtime.Started = true;
    if (action == Action::Start)
        Remove(id);
    if (action == Action::Replace)
    {
        Script(id).Runtime.reset();
        Check(!observed.expired(), "replaced runtime not pinned");
    }
    if (action == Action::Reuse)
    {
        auto shared = observed.lock();
        Remove(id);
        Check(Add() == id, "fixture failed to recycle entity id");
        Script(id).Runtime = shared; // even a matching runtime cannot turn a new generation into the old one
    }
    return true;
}

bool Una::VirtualMachine::InvokeOnUpdate(ScriptRuntimeInstance&, EntityID id, float)
{
    ++updates;
    if (action == Action::Update)
        Remove(id);
    return true;
}

bool Una::VirtualMachine::InvokeOnDestroy(ScriptRuntimeInstance&, EntityID id)
{
    ++stops;
    if (stops == 1)
        Remove(id);
    return true;
}

int main()
{
    SystemManager::Init();
    for (auto test : {Action::Initialize, Action::Relocate, Action::Start, Action::Replace,
                      Action::Reuse, Action::Update, Action::Stop, Action::Fixed, Action::ContactA, Action::ContactB})
    {
        action = test;
        starts = updates = stops = 0;
        Registry::Init();
        if (action == Action::Relocate)
        {
            victim = Add();
            Script(victim).Enabled = false;
        }
        const auto id = Add();
        observed = Script(id).Runtime;
        if (action == Action::Stop)
        {
            Script(id).Runtime->Started = true;
            const auto survivor = Add();
            Script(survivor).Runtime->Started = true;
            ScriptSystem::OnStopPlay();
            Check(stops == 2 && !Script(survivor).Runtime->Started, "shutdown skipped the moved script");
        }
        else if (action == Action::Fixed || action == Action::ContactA || action == Action::ContactB)
        {
            ScriptSystem scripts;
            scripts.Init();
            ProjectManager::Play();
            scripts.Update();
            if (action == Action::Fixed)
                SystemManager::GetSystem<PhysicsSystem>()->Update();
            else
            {
                pendingContact = id;
                scripts.Update();
            }
            Check(observed.expired() && updates == 1, "physics callback lifetime or dispatch mismatch");
            scripts.Uninit();
        }
        else
        {
            if (action == Action::Initialize)
                ++Script(id).Revision; // exercise EnsureCompiledInBatch's initialization path
            ProjectManager::Play();
            ScriptSystem{}.Update();
            Check(starts == (action == Action::Initialize ? 0u : 1u), "started detached script");
            Check(updates == (action == Action::Update || action == Action::Relocate ? 1u : 0u),
                  "update owner mismatch");
        }
        Registry::Init();
        Check(observed.expired(), "callback pin leaked");
    }
    std::puts("script callback lifetime regression passed");
}
