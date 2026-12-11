#pragma once

#include "systembase.h"
#include "physicsbackend.h"
#include "pmxphysicsdata.h"
#include "ecs.h"
#include <array>
#include <memory>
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
    };

    struct BoneRigRuntime
    {
        PhysicsEngine Engine = PhysicsEngine::Bullet;
        int ModelId = -1;
        uint64_t SettingsHash = 0;
        PmxBoneRig Rig;
    };

    array<unique_ptr<IPhysicsBackend>, 3> m_Backends{};
    unordered_map<EntityID, EntityBodyRuntime> m_EntityBodies{};
    unordered_map<EntityID, BoneRigRuntime> m_BoneRigs{};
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
    void ApplyRuntimeVelocity(EntityID entity,
                              const DirectX::XMFLOAT3& linearVelocity,
                              const DirectX::XMFLOAT3& angularVelocity);
    void SyncRuntimeBodyTransform(EntityID entity);
};
