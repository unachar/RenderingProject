#pragma once

#include "systembase.h"
#include "physicsbackend.h"
#include "pmxphysicsdata.h"
#include "ecs.h"
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

struct PhysicsSettings
{
    float FixedTimeStep = 1.0f / 60.0f;
    int MaxSubSteps = 5;
    float MaxAccumulatedTime = 0.1f;
    float TimeScale = 1.0f;
    DirectX::XMFLOAT3 Gravity = {0.0f, -9.81f, 0.0f};
};

class AnimationModelResource;
struct TransformComponent;

// エンティティのコライダーが、ワールドでどの位置・向き・大きさになるか。
// 物理ボディの作成とエディターのギズモ描画が同じ計算を使うためのもの。
struct PhysicsColliderGeometry
{
    PhysicsShape Shape = PhysicsShape::Box;
    DirectX::XMFLOAT3 Center = {0.0f, 0.0f, 0.0f};        // ワールド座標（Collider Center を反映済み）
    DirectX::XMFLOAT4 Rotation = {0.0f, 0.0f, 0.0f, 1.0f}; // ワールドの回転（クォータニオン）
    DirectX::XMFLOAT3 HalfExtent = {0.5f, 0.5f, 0.5f};     // Box（Mesh のフォールバックも）
    float Radius = 0.5f;                                   // Sphere / Capsule
    float Height = 1.0f;                                   // Capsule の円柱部分の長さ（半球は含まない）
    DirectX::XMFLOAT3 Scale = {1.0f, 1.0f, 1.0f};          // Transform の拡縮の絶対値（Mesh の頂点に掛ける）
};

PhysicsColliderGeometry ComputeColliderGeometry(const PhysicsComponent& physics, const TransformComponent& transform);

struct StaticMeshData;

// Borrowed CPU geometry for the current frame. Never retain the span in a gizmo or body cache.
struct PhysicsMeshSource
{
    std::span<const StaticMeshData> Meshes;
    uint64_t Id = 0;
};

PhysicsMeshSource GetColliderMeshSource(EntityID entity);

// Editor-owned cache; a running body and the pre-play preview have different invalidation keys.
struct PhysicsMeshDebugCache
{
    bool Valid = false;
    PhysicsEngine Engine = PhysicsEngine::Bullet;
    PhysicsBodyHandle Body = kInvalidPhysicsBody;
    uint64_t PlaySession = 0;
    uint64_t SourceId = 0;
    DirectX::XMFLOAT3 Scale{};
    DirectX::XMFLOAT3 ColliderCenter{};
    DirectX::XMFLOAT3 HalfExtent{};
    PhysicsMeshDebugWire Wire;
};

// 接触イベント（Unity の OnCollisionEnter / Stay / Exit、OnTriggerEnter / Stay / Exit に対応）
enum class PhysicsContactPhase : uint8_t
{
    Enter = 0, // この固定ステップで接触し始めた
    Stay = 1,  // 前の固定ステップから接触し続けている
    Exit = 2,  // この固定ステップで離れた（相手が消えた場合も含む）
};

struct PhysicsContactEvent
{
    PhysicsContactPhase Phase = PhysicsContactPhase::Enter;
    bool IsTrigger = false;
    EntityID EntityA = g_kINVALID_ENTITY;
    EntityID EntityB = g_kINVALID_ENTITY;
    DirectX::XMFLOAT3 Point = {0.0f, 0.0f, 0.0f};  // Exit では最後に接触していた点
    DirectX::XMFLOAT3 Normal = {0.0f, 1.0f, 0.0f}; // B から A へ向かう（A を押し出す向き）
};

class PmxBoneRig
{
    struct BodyRuntime
    {
        PhysicsBodyHandle Body = kInvalidPhysicsBody;
        std::string BoneName;
        uint8_t Operation = 0;
        DirectX::XMFLOAT4X4 Offset{};
        DirectX::XMFLOAT4X4 InverseOffset{};
    };

    std::vector<BodyRuntime> m_Bodies;
    std::vector<PhysicsJointHandle> m_Joints;

  public:
    void Build(IPhysicsBackend& backend, AnimationModelResource& model, const PhysicsComponent& physics,
               const TransformComponent& transform, uint64_t userDataPrefix = 0);
    void Destroy(IPhysicsBackend& backend);
    void SyncBodies(IPhysicsBackend& backend, AnimationModelResource& model,
                    const TransformComponent& transform, bool reset = false) const;
    void Apply(const IPhysicsBackend& backend, AnimationModelResource& model, const TransformComponent& transform) const;
    size_t BodyCount() const;
    size_t JointCount() const { return m_Joints.size(); }
};

class PhysicsSystem final : public SystemBase
{
    struct EntityBodyRuntime
    {
        PhysicsEngine Engine = PhysicsEngine::Bullet;
        PhysicsBodyHandle Body = kInvalidPhysicsBody;
        uint64_t SettingsHash = 0;
        uint64_t MeshSourceId = 0;
    };

    struct BoneRigRuntime
    {
        PhysicsEngine Engine = PhysicsEngine::Bullet;
        int ModelId = -1;
        uint64_t SettingsHash = 0;
        PmxBoneRig Rig;
    };

    // 接触中のエンティティの組（小さい番号を先に並べる）と、トリガーかどうか
    struct ContactPairKey
    {
        EntityID First = g_kINVALID_ENTITY;
        EntityID Second = g_kINVALID_ENTITY;
        bool IsTrigger = false;

        auto operator<=>(const ContactPairKey&) const = default;
    };

    array<unique_ptr<IPhysicsBackend>, 3> m_Backends{};
    unordered_map<EntityID, EntityBodyRuntime> m_EntityBodies{};
    unordered_map<EntityID, BoneRigRuntime> m_BoneRigs{};
    map<ContactPairKey, PhysicsContactEvent> m_TouchingPairs{}; // 前の固定ステップで接触していた組
    vector<PhysicsContactEvent> m_PendingContactEvents{};        // まだスクリプトへ渡していないイベント
    vector<PhysicsContact> m_ContactScratch{};
    function<void(float)> m_FixedUpdateListener{};
    PhysicsSettings m_Settings{};
    double m_Accumulator = 0.0;
    uint64_t m_PlaySession = 0;
    uint64_t m_PoseApplySerial = 0;
    int m_LastSubStepCount = 0;
    uint8_t m_ActiveEngineMask = 0;

    IPhysicsBackend* GetBackend(PhysicsEngine engine) const;
    void ClearRuntime();
    void DestroyEntityBody(EntityID entity);
    void DestroyBoneRig(EntityID entity);
    void SynchronizeRuntimeObjects();
    void CreateEntityBody(EntityID entity);
    void CreateBoneRig(EntityID entity);
    void SynchronizeKinematicBodies();
    void ApplySimulationResults();
    void StepFixed(float fixedDeltaTime);
    void CollectContactEvents();

  public:
    void Init() override;
    void Uninit() override;
    void Update() override;

    PhysicsSettings& GetSettings()
    {
        return m_Settings;
    }

    const PhysicsSettings& GetSettings() const
    {
        return m_Settings;
    }

    int GetLastSubStepCount() const
    {
        return m_LastSubStepCount;
    }

    uint64_t GetPoseApplySerial() const
    {
        return m_PoseApplySerial;
    }

    size_t GetEntityBodyCount() const
    {
        return m_EntityBodies.size();
    }

    size_t GetBoneRigCount() const
    {
        return m_BoneRigs.size();
    }

    size_t GetBoneBodyCount() const;
    size_t GetBoneJointCount() const;
    bool IsBackendAvailable(PhysicsEngine engine) const;
    const char* GetBackendName(PhysicsEngine engine) const;
    void ResetSimulation();
    // 重力を変更し、初期化済みのすべてのバックエンドへ即座に反映する
    void SetGravity(const DirectX::XMFLOAT3& gravity);
    bool GetRuntimeVelocity(EntityID entity, DirectX::XMFLOAT3& linear, DirectX::XMFLOAT3& angular) const;
    void ApplyRuntimeVelocity(EntityID entity,
                              const DirectX::XMFLOAT3& linearVelocity,
                              const DirectX::XMFLOAT3& angularVelocity);
    void SyncRuntimeBodyTransform(EntityID entity);
    void UpdateMeshDebugWire(EntityID entity, const PhysicsComponent& physics, const PhysicsColliderGeometry& geometry,
                             PhysicsMeshDebugCache& cache, PhysicsTransform& pose) const;

    // たまった接触イベントを outEvents へ移す（呼んだ後は空になる）。発生順に並ぶ。
    void TakeContactEvents(vector<PhysicsContactEvent>& outEvents);

    // Consume undeliverable events but keep queue capacity and the published touching pairs.
    void DiscardContactEvents()
    {
        m_PendingContactEvents.clear();
    }

    // 直前の固定ステップで接触しているエンティティの組（エディターの接触点ギズモ用）
    const map<ContactPairKey, PhysicsContactEvent>& GetTouchingPairs() const
    {
        return m_TouchingPairs;
    }

    // 固定ステップ（物理の 1 ステップ）の直前に毎回呼ばれる関数を登録する。Unity の FixedUpdate に当たる。
    void SetFixedUpdateListener(function<void(float)> listener)
    {
        m_FixedUpdateListener = move(listener);
    }
};
