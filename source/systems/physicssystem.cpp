#include "pch.h"
#include "transformmath.h"
#include "physicssystem.h"
#include "componentmanager.h"
#include "projectmanager.h"
#include "world.h"
#include "modelmanager.h"
#include "animationmodel.h"
#include <bit>
#include <optional>
#include <unordered_set>

size_t EngineIndex(PhysicsEngine engine)
{
    const int value = static_cast<int>(engine);
    if (value >= 0 && value < 3)
    {
        return static_cast<size_t>(value);
    }
    return 0;
}

void HashCombine(uint64_t& hash, uint64_t value)
{
    hash ^= value + 0x9e3779b97f4a7c15ull + (hash << 6) + (hash >> 2);
}

void HashFloat(uint64_t& hash, float value)
{
    HashCombine(hash, bit_cast<uint32_t>(value));
}

void HashFloat3(uint64_t& hash, const XMFLOAT3& value)
{
    HashFloat(hash, value.x);
    HashFloat(hash, value.y);
    HashFloat(hash, value.z);
}

uint64_t GetSettingsHash(const PhysicsComponent& physics, const TransformComponent& transform)
{
    uint64_t hash = 1469598103934665603ull;
    HashCombine(hash, physics.SettingsRevision);
    HashCombine(hash, static_cast<uint64_t>(physics.UsePhysics));
    HashCombine(hash, static_cast<uint64_t>(physics.UsePhysicsBone));
    HashCombine(hash, static_cast<uint64_t>(physics.UsePhysicsEngine));
    HashCombine(hash, static_cast<uint64_t>(physics.BodyType));
    HashCombine(hash, static_cast<uint64_t>(physics.Shape));
    HashCombine(hash, static_cast<uint64_t>(physics.ColliderRole));
    HashFloat3(hash, physics.ColliderCenter);
    HashFloat3(hash, physics.ColliderSize);
    HashFloat(hash, physics.SphereRadius);
    HashFloat(hash, physics.CapsuleRadius);
    HashFloat(hash, physics.CapsuleHeight);
    HashFloat3(hash, physics.Velocity);
    HashFloat3(hash, physics.AngularVelocity);
    HashFloat(hash, physics.Mass);
    HashFloat(hash, physics.Friction);
    HashFloat(hash, physics.Restitution);
    HashFloat(hash, physics.LinearDamping);
    HashFloat(hash, physics.AngularDamping);
    HashFloat(hash, physics.GravityFactor);
    HashCombine(hash, physics.UseGravity);
    HashCombine(hash, physics.EnableContinuousCollision);
    HashCombine(hash, physics.AllowSleeping);
    HashCombine(hash, physics.IsTrigger);
    HashFloat(hash, physics.PmxMassScale);
    HashFloat(hash, physics.PmxDampingScale);
    HashFloat(hash, physics.PmxStiffnessScale);
    HashFloat(hash, physics.PmxColliderScale);
    HashCombine(hash, physics.CollisionLayer);
    HashCombine(hash, physics.CollisionMask);
    HashFloat3(hash, transform.Scale);
    return hash;
}

XMMATRIX BuildEntityWorld(const TransformComponent& transform)
{
    return TransformMath::World(transform);
}

XMMATRIX BuildEntityRotation(const TransformComponent& transform)
{
    return TransformMath::RotationXYZ(transform.Rotation);
}

PhysicsTransform DecomposePhysicsTransform(FXMMATRIX matrix)
{
    XMVECTOR scale{};
    XMVECTOR rotation{};
    XMVECTOR translation{};
    PhysicsTransform result{};
    if (XMMatrixDecompose(&scale, &rotation, &translation, matrix))
    {
        XMStoreFloat3(&result.Position, translation);
        XMStoreFloat4(&result.Rotation, XMQuaternionNormalize(rotation));
    }
    return result;
}

namespace
{
    struct RigModelSpace
    {
        XMMATRIX WorldInverse;
        XMMATRIX RotationInverse;

        explicit RigModelSpace(const TransformComponent& transform)
            : WorldInverse(XMMatrixInverse(nullptr, BuildEntityWorld(transform))),
              RotationInverse(XMMatrixTranspose(BuildEntityRotation(transform)))
        {
        }

        XMMATRIX Convert(const PhysicsTransform& body) const
        {
            const XMVECTOR modelPosition = XMVector3TransformCoord(XMLoadFloat3(&body.Position), WorldInverse);
            const XMMATRIX modelRotation = XMMatrixRotationQuaternion(XMLoadFloat4(&body.Rotation)) * RotationInverse;
            XMFLOAT3 position{};
            XMStoreFloat3(&position, modelPosition);
            return modelRotation * XMMatrixTranslation(position.x, position.y, position.z);
        }
    };
}

XMMATRIX BuildPmxTransform(const XMFLOAT3& rotation, const XMFLOAT3& position)
{
    return TransformMath::RotationTranslation(rotation, position);
}

XMFLOAT3 AbsoluteScale(const TransformComponent& transform)
{
    return {max(fabsf(transform.Scale.x), 0.0001f), max(fabsf(transform.Scale.y), 0.0001f),
            max(fabsf(transform.Scale.z), 0.0001f)};
}

// PMX ボーン物理のボディは UserData の上位 32 ビットに持ち主のエンティティ、このビットに印を持つ。
// 印が無ければ UserData はそのままエンティティ番号（通常の剛体）。
constexpr uint64_t kBoneBodyUserDataFlag = 1ull << 31;

EntityID EntityFromBodyUserData(uint64_t userData)
{
    if ((userData & kBoneBodyUserDataFlag) != 0)
    {
        return static_cast<EntityID>(userData >> 32);
    }
    return static_cast<EntityID>(userData);
}

namespace
{
    PhysicsTransform BuildColliderPose(const PhysicsComponent& physics, const TransformComponent& transform)
    {
        const XMMATRIX world = BuildEntityWorld(transform);
        PhysicsTransform pose{};
        XMStoreFloat3(&pose.Position, XMVector3Transform(XMLoadFloat3(&physics.ColliderCenter), world));
        // Use render X-Y-Z, not RollPitchYaw (Z-X-Y). Keep scale and shear out of the quaternion.
        const XMVECTOR rotation = XMQuaternionRotationMatrix(BuildEntityRotation(transform));
        XMStoreFloat4(&pose.Rotation, XMQuaternionNormalize(rotation));
        return pose;
    }
}

PhysicsColliderGeometry ComputeColliderGeometry(const PhysicsComponent& physics, const TransformComponent& transform)
{
    PhysicsColliderGeometry geometry{};
    geometry.Shape = physics.Shape;
    geometry.Scale = AbsoluteScale(transform);
    const XMFLOAT3& scale = geometry.Scale;

    const PhysicsTransform pose = BuildColliderPose(physics, transform);
    geometry.Center = pose.Position;
    geometry.Rotation = pose.Rotation;

    geometry.HalfExtent = {max(fabsf(physics.ColliderSize.x) * scale.x * 0.5f, 0.001f),
                           max(fabsf(physics.ColliderSize.y) * scale.y * 0.5f, 0.001f),
                           max(fabsf(physics.ColliderSize.z) * scale.z * 0.5f, 0.001f)};
    float radius;
    if (physics.Shape == PhysicsShape::Sphere)
    {
        radius = physics.SphereRadius;
    }
    else
    {
        radius = physics.CapsuleRadius;
    }
    geometry.Radius = max(radius * max(scale.x, scale.z), 0.001f);
    geometry.Height = max(physics.CapsuleHeight * scale.y, 0.001f);
    return geometry;
}

void SetEntityFromBodyTransform(TransformComponent& transform, const PhysicsComponent& physics,
                                const PhysicsTransform& bodyTransform)
{
    XMMATRIX rotationMatrix = XMMatrixRotationQuaternion(XMLoadFloat4(&bodyTransform.Rotation));
    const XMFLOAT3 scale = AbsoluteScale(transform);
    XMVECTOR localCenter = XMVectorSet(physics.ColliderCenter.x * scale.x, physics.ColliderCenter.y * scale.y,
                                       physics.ColliderCenter.z * scale.z, 0.0f);
    XMFLOAT3 rotatedCenter{};
    XMStoreFloat3(&rotatedCenter, XMVector3TransformNormal(localCenter, rotationMatrix));
    transform.Position = {bodyTransform.Position.x - rotatedCenter.x, bodyTransform.Position.y - rotatedCenter.y,
                          bodyTransform.Position.z - rotatedCenter.z};

    XMFLOAT4X4 r{};
    XMStoreFloat4x4(&r, rotationMatrix);
    const float horizontal = std::hypot(r._11, r._12);
    transform.Rotation.y = atan2f(-r._13, horizontal);
    if (horizontal > 0.00001f)
    {
        transform.Rotation.z = atan2f(r._12, r._11);
        // Project out Z using row 1: these terms are sin(X)*cos(Y) and cos(X)*cos(Y).
        // Sharing Z's estimate preserves the combined angle even as Y approaches +/-90 degrees.
        transform.Rotation.x = atan2f(r._31 * r._12 - r._32 * r._11, r._22 * r._11 - r._21 * r._12);
    }
    else
    {
        transform.Rotation.x = atan2f(-r._32, r._22);
        transform.Rotation.z = 0.0f;
    }
    transform.IsDirty = true;
}

IPhysicsBackend* PhysicsSystem::GetBackend(PhysicsEngine engine) const
{
    return m_Backends[EngineIndex(engine)].get();
}

void PhysicsSystem::Init()
{
    m_Backends[0] = CreateBulletPhysicsBackend();
    m_Backends[1] = CreateJoltPhysicsBackend();
    m_Backends[2] = CreatePhysXPhysicsBackend();
    for (auto& backend : m_Backends)
    {
        if (!backend || !backend->Init())
        {
            if (backend)
            {
                Debug::Log("ERROR: %s physics backend failed to initialize\n", backend->GetName());
            }
            continue;
        }
        backend->SetGravity(m_Settings.Gravity);
        Debug::Log("%s physics backend initialized\n", backend->GetName());
    }
}

void PhysicsSystem::Uninit()
{
    ClearRuntime();
    for (auto it = m_Backends.rbegin(); it != m_Backends.rend(); ++it)
    {
        if (*it)
        {
            (*it)->Shutdown();
            it->reset();
        }
    }
}

void PhysicsSystem::ClearRuntime()
{
    vector<EntityID> rigs;
    rigs.reserve(m_BoneRigs.size());
    for (const auto& pair : m_BoneRigs)
    {
        rigs.push_back(pair.first);
    }
    for (EntityID entity : rigs)
    {
        DestroyBoneRig(entity);
    }
    vector<EntityID> entities;
    entities.reserve(m_EntityBodies.size());
    for (const auto& pair : m_EntityBodies)
    {
        entities.push_back(pair.first);
    }
    for (EntityID entity : entities)
    {
        DestroyEntityBody(entity);
    }
    m_Accumulator = 0.0;
    m_LastSubStepCount = 0;
    m_ActiveEngineMask = 0;
    // 再生の終了・やり直しでは、接触していた組も捨てる（Exit は送らない）
    m_TouchingPairs.clear();
    m_PendingContactEvents.clear();
}

void PhysicsSystem::DestroyEntityBody(EntityID entity)
{
    auto it = m_EntityBodies.find(entity);
    if (it == m_EntityBodies.end())
    {
        return;
    }
    if (IPhysicsBackend* backend = GetBackend(it->second.Engine))
    {
        backend->DestroyBody(it->second.Body);
    }
    m_EntityBodies.erase(it);
}

void PhysicsSystem::DestroyBoneRig(EntityID entity)
{
    auto it = m_BoneRigs.find(entity);
    if (it == m_BoneRigs.end())
    {
        return;
    }
    if (IPhysicsBackend* backend = GetBackend(it->second.Engine))
    {
        it->second.Rig.Destroy(*backend);
    }
    m_BoneRigs.erase(it);
}

PhysicsMeshSource GetColliderMeshSource(EntityID entity)
{
    if (ComponentManager::HasComponent<StaticModelComponent>(entity))
    {
        const auto& model = ComponentManager::GetComponentUnchecked<StaticModelComponent>(entity);
        const auto* resource = ModelManager::GetStaticModel(model.ModelId);
        if (resource && resource->GetMeshCount() != 0)
        {
            return {{&resource->GetMeshData(0), resource->GetMeshCount()}, resource->GetColliderMeshId()};
        }
    }

    // Editor primitives keep their CPU triangle list on MeshComponent, not StaticModelComponent.
    if (!ComponentManager::HasComponent<MeshComponent>(entity))
        return {};
    const auto& mesh = ComponentManager::GetComponentUnchecked<MeshComponent>(entity);
    const auto* data = mesh.NaniteMesh.get();
    if (!data || data->CpuVertices.empty())
        return {};

    // UploadVertices may reuse the allocation; key on its content, not the GPU buffer address.
    uint64_t id = mesh.GeometryHash;
    HashCombine(id, data->CpuVertices.size());
    HashCombine(id, data->CpuIndices.size());
    return {{data, 1}, id | (uint64_t{1} << 63)};
}

namespace
{
    PhysicsMeshSource CollisionSource(EntityID entity, const PhysicsComponent& physics)
    {
        if (physics.Shape != PhysicsShape::Mesh || physics.UsePhysicsEngine == PhysicsEngine::PhysX)
            return {};
        return GetColliderMeshSource(entity);
    }

    void AppendMeshColliderVertices(PhysicsMeshSource source, const XMFLOAT3& center, const XMFLOAT3& scale,
                                    std::vector<XMFLOAT3>& vertices)
    {
        size_t vertexCount = 0;
        for (const auto& mesh : source.Meshes)
            vertexCount += mesh.CpuVertices.size();
        vertices.reserve(vertices.size() + vertexCount);
        for (const auto& mesh : source.Meshes)
        {
            for (const auto& vertex : mesh.CpuVertices)
            {
                vertices.push_back({(vertex.Position.x - center.x) * scale.x,
                                    (vertex.Position.y - center.y) * scale.y,
                                    (vertex.Position.z - center.z) * scale.z});
            }
        }
    }
}

void PhysicsSystem::UpdateMeshDebugWire(EntityID entity, const PhysicsComponent& physics,
                                       const PhysicsColliderGeometry& geometry, PhysicsMeshDebugCache& cache,
                                       PhysicsTransform& pose) const
{
    pose = {geometry.Center, geometry.Rotation};
    const auto runtime = ProjectManager::IsPlaying() ? m_EntityBodies.find(entity) : m_EntityBodies.end();
    if (runtime != m_EntityBodies.end())
    {
        const auto& body = runtime->second;
        const auto* backend = GetBackend(body.Engine);
        if (backend && backend->GetBodyTransform(body.Body, pose))
        {
            if (!cache.Valid || cache.Engine != body.Engine || cache.Body != body.Body || cache.PlaySession != m_PlaySession)
            {
                cache.Wire = backend->ReadMeshDebugWire(body.Body);
                cache.Valid = true;
                cache.Engine = body.Engine;
                cache.Body = body.Body;
                cache.PlaySession = m_PlaySession;
            }
            return;
        }
    }

    const auto* backend = GetBackend(physics.UsePhysicsEngine);
    if (!backend || !backend->IsAvailable())
    {
        cache = {};
        return;
    }
    const auto source = CollisionSource(entity, physics);
    if (cache.Valid && cache.Body == kInvalidPhysicsBody && cache.Engine == physics.UsePhysicsEngine &&
        cache.SourceId == source.Id && TransformMath::Same(cache.Scale, geometry.Scale) &&
        TransformMath::Same(cache.ColliderCenter, physics.ColliderCenter) &&
        TransformMath::Same(cache.HalfExtent, geometry.HalfExtent))
        return;

    PhysicsBodyDesc desc;
    desc.Shape = PhysicsShape::Mesh;
    desc.HalfExtent = geometry.HalfExtent;
    AppendMeshColliderVertices(source, physics.ColliderCenter, geometry.Scale, desc.MeshVertices);
    cache.Wire = backend->BuildMeshDebugWire(desc);
    cache.Valid = true;
    cache.Engine = physics.UsePhysicsEngine;
    cache.Body = kInvalidPhysicsBody;
    cache.SourceId = source.Id;
    cache.Scale = geometry.Scale;
    cache.ColliderCenter = physics.ColliderCenter;
    cache.HalfExtent = geometry.HalfExtent;
}

void PhysicsSystem::CreateEntityBody(EntityID entity)
{
    if (!ComponentManager::HasComponent<PhysicsComponent>(entity) ||
        !ComponentManager::HasComponent<TransformComponent>(entity))
    {
        return;
    }
    const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
    IPhysicsBackend* backend = GetBackend(physics.UsePhysicsEngine);
    if (!backend || !backend->IsAvailable())
    {
        return;
    }

    const PhysicsColliderGeometry geometry = ComputeColliderGeometry(physics, transform);
    PhysicsBodyDesc desc{};
    desc.BodyType = physics.BodyType;
    desc.Shape = physics.Shape;
    desc.Transform.Position = geometry.Center;
    desc.Transform.Rotation = geometry.Rotation;
    desc.HalfExtent = geometry.HalfExtent;
    desc.Radius = geometry.Radius;
    desc.Height = geometry.Height;
    const auto source = CollisionSource(entity, physics);
    AppendMeshColliderVertices(source, physics.ColliderCenter, geometry.Scale, desc.MeshVertices);
    desc.Mass = physics.Mass;
    desc.Friction = physics.Friction;
    desc.Restitution = physics.Restitution;
    desc.LinearDamping = physics.LinearDamping;
    desc.AngularDamping = physics.AngularDamping;
    if (physics.UseGravity)
    {
        desc.GravityFactor = physics.GravityFactor;
    }
    else
    {
        desc.GravityFactor = 0.0f;
    }
    desc.ContinuousCollision = physics.EnableContinuousCollision;
    desc.AllowSleeping = physics.AllowSleeping;
    desc.IsTrigger = physics.IsTrigger;
    desc.CollisionLayer = physics.CollisionLayer;
    desc.CollisionMask = physics.CollisionMask;
    desc.UserData = entity;
    const PhysicsBodyHandle body = backend->CreateBody(desc);
    if (body == kInvalidPhysicsBody)
    {
        return;
    }
    backend->SetBodyVelocity(body, physics.Velocity, physics.AngularVelocity);
    m_EntityBodies[entity] = {physics.UsePhysicsEngine, body, GetSettingsHash(physics, transform), source.Id};
}

void PhysicsSystem::CreateBoneRig(EntityID entity)
{
    if (!ComponentManager::HasComponent<PhysicsComponent>(entity) ||
        !ComponentManager::HasComponent<TransformComponent>(entity) ||
        !ComponentManager::HasComponent<AnimationModelComponent>(entity))
    {
        return;
    }
    const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
    const auto& animation = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
    AnimationModelResource* model = ModelManager::GetAnimModel(animation.ModelId);
    IPhysicsBackend* backend = GetBackend(physics.UsePhysicsEngine);
    if (!model || !model->HasPmxPhysics() || !backend || !backend->IsAvailable())
    {
        return;
    }

    BoneRigRuntime rig{};
    rig.Engine = physics.UsePhysicsEngine;
    rig.ModelId = animation.ModelId;
    rig.SettingsHash = GetSettingsHash(physics, transform);
    rig.Rig.Build(*backend, *model, physics, transform, (static_cast<uint64_t>(entity) << 32) | kBoneBodyUserDataFlag);
    m_BoneRigs[entity] = move(rig);
}

void PmxBoneRig::Build(IPhysicsBackend& backend, AnimationModelResource& model,
                       const PhysicsComponent& physics, const TransformComponent& transform, uint64_t userDataPrefix)
{
    const XMMATRIX entityWorld = BuildEntityWorld(transform);
    const XMFLOAT3 scale = AbsoluteScale(transform);
    const float uniformScale = max(scale.x, max(scale.y, scale.z)) * max(physics.PmxColliderScale, 0.001f);

    const auto& rigidBodies = model.GetPmxRigidBodies();
    m_Bodies.reserve(rigidBodies.size());
    for (size_t bodyIndex = 0; bodyIndex < rigidBodies.size(); ++bodyIndex)
    {
        const PmxRigidBodyData& pmx = rigidBodies[bodyIndex];
        const XMMATRIX rigidModel = BuildPmxTransform(pmx.Rotation, pmx.Position);
        XMMATRIX boneGlobal = XMMatrixIdentity();
        XMFLOAT4X4 storedBone{};
        const bool hasBone = !pmx.BoneName.empty() && model.GetBoneBindGlobalTransform(pmx.BoneName, storedBone);
        if (hasBone)
        {
            boneGlobal = XMLoadFloat4x4(&storedBone);
        }
        XMVECTOR determinant{};
        XMMATRIX offset;
        if (hasBone)
        {
            offset = XMMatrixMultiply(rigidModel, XMMatrixInverse(&determinant, boneGlobal));
        }
        else
        {
            offset = rigidModel;
        }
        const XMMATRIX inverseOffset = XMMatrixInverse(&determinant, offset);

        PhysicsBodyDesc desc{};
        if (pmx.Operation == 0)
        {
            desc.BodyType = PhysicsBodyType::Kinematic;
        }
        else
        {
            desc.BodyType = PhysicsBodyType::Dynamic;
        }
        if (pmx.Shape == 0)
        {
            desc.Shape = PhysicsShape::Sphere;
        }
        else
        {
            PhysicsShape shape;
            if (pmx.Shape == 2)
            {
                shape = PhysicsShape::Capsule;
            }
            else
            {
                shape = PhysicsShape::Box;
            }
            desc.Shape = (shape);
        }
        desc.Transform = DecomposePhysicsTransform(XMMatrixMultiply(rigidModel, entityWorld));
        desc.HalfExtent = {max(fabsf(pmx.Size.x) * scale.x * physics.PmxColliderScale, 0.001f),
                           max(fabsf(pmx.Size.y) * scale.y * physics.PmxColliderScale, 0.001f),
                           max(fabsf(pmx.Size.z) * scale.z * physics.PmxColliderScale, 0.001f)};
        desc.Radius = max(fabsf(pmx.Size.x) * uniformScale, 0.001f);
        desc.Height = max(fabsf(pmx.Size.y) * uniformScale, 0.001f);
        desc.Mass = max(pmx.Mass * physics.PmxMassScale, 0.0001f);
        desc.Friction = pmx.Friction;
        desc.Restitution = pmx.Restitution;
        desc.LinearDamping = pmx.LinearDamping * physics.PmxDampingScale;
        desc.AngularDamping = pmx.AngularDamping * physics.PmxDampingScale;
        if (physics.UseGravity)
        {
            desc.GravityFactor = physics.GravityFactor;
        }
        else
        {
            desc.GravityFactor = 0.0f;
        }
        desc.ContinuousCollision = physics.EnableContinuousCollision;
        desc.AllowSleeping = physics.AllowSleeping;
        desc.CollisionLayer = pmx.CollisionGroup;
        desc.CollisionMask = static_cast<uint16_t>(~pmx.CollisionMask);
        desc.UserData = userDataPrefix | bodyIndex;

        BodyRuntime runtime{};
        runtime.Body = backend.CreateBody(desc);
        runtime.BoneName = pmx.BoneName;
        runtime.Operation = pmx.Operation;
        XMStoreFloat4x4(&runtime.Offset, offset);
        XMStoreFloat4x4(&runtime.InverseOffset, inverseOffset);
        m_Bodies.push_back(move(runtime));
    }

    const auto& joints = model.GetPmxJoints();
    m_Joints.reserve(joints.size());
    for (const PmxJointData& pmx : joints)
    {
        if (pmx.RigidBodyA < 0 || pmx.RigidBodyB < 0 || pmx.RigidBodyA >= static_cast<int32_t>(m_Bodies.size()) ||
            pmx.RigidBodyB >= static_cast<int32_t>(m_Bodies.size()))
        {
            continue;
        }
        const PhysicsBodyHandle bodyA = m_Bodies[static_cast<size_t>(pmx.RigidBodyA)].Body;
        const PhysicsBodyHandle bodyB = m_Bodies[static_cast<size_t>(pmx.RigidBodyB)].Body;
        if (bodyA == kInvalidPhysicsBody || bodyB == kInvalidPhysicsBody)
        {
            continue;
        }
        PhysicsJointDesc desc{};
        desc.BodyA = bodyA;
        desc.BodyB = bodyB;
        desc.Frame =
            DecomposePhysicsTransform(XMMatrixMultiply(BuildPmxTransform(pmx.Rotation, pmx.Position), entityWorld));
        desc.LinearLimitMin = {pmx.LinearLimitMin.x * scale.x, pmx.LinearLimitMin.y * scale.y,
                               pmx.LinearLimitMin.z * scale.z};
        desc.LinearLimitMax = {pmx.LinearLimitMax.x * scale.x, pmx.LinearLimitMax.y * scale.y,
                               pmx.LinearLimitMax.z * scale.z};
        desc.AngularLimitMin = pmx.AngularLimitMin;
        desc.AngularLimitMax = pmx.AngularLimitMax;
        desc.LinearSpring = {pmx.LinearSpring.x * physics.PmxStiffnessScale,
                             pmx.LinearSpring.y * physics.PmxStiffnessScale,
                             pmx.LinearSpring.z * physics.PmxStiffnessScale};
        desc.AngularSpring = {pmx.AngularSpring.x * physics.PmxStiffnessScale,
                              pmx.AngularSpring.y * physics.PmxStiffnessScale,
                              pmx.AngularSpring.z * physics.PmxStiffnessScale};
        const PhysicsJointHandle joint = backend.CreateJoint(desc);
        if (joint != kInvalidPhysicsJoint)
        {
            m_Joints.push_back(joint);
        }
    }
}

void PhysicsSystem::SynchronizeRuntimeObjects()
{
    vector<EntityID> staleBodies;
    for (const auto& [entity, runtime] : m_EntityBodies)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            staleBodies.push_back(entity);
            continue;
        }
        const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        if (!physics.UsePhysics || physics.UsePhysicsBone || runtime.Engine != physics.UsePhysicsEngine ||
            runtime.SettingsHash != GetSettingsHash(physics, transform) ||
            runtime.MeshSourceId != CollisionSource(entity, physics).Id)
        {
            staleBodies.push_back(entity);
        }
    }
    for (EntityID entity : staleBodies)
    {
        DestroyEntityBody(entity);
    }

    vector<EntityID> staleRigs;
    for (const auto& [entity, runtime] : m_BoneRigs)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity) ||
            !ComponentManager::HasComponent<AnimationModelComponent>(entity))
        {
            staleRigs.push_back(entity);
            continue;
        }
        const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        const auto& animation = ComponentManager::GetComponentUnchecked<AnimationModelComponent>(entity);
        if (!physics.UsePhysics || !physics.UsePhysicsBone || runtime.Engine != physics.UsePhysicsEngine ||
            runtime.ModelId != animation.ModelId || runtime.SettingsHash != GetSettingsHash(physics, transform))
        {
            staleRigs.push_back(entity);
        }
    }
    for (EntityID entity : staleRigs)
    {
        DestroyBoneRig(entity);
    }

    // With no removals, the validated bodies and rigs are disjoint (UsePhysicsBone)
    // subsets of the dense physics list. Equal counts leave nothing to create.
    const bool removed = !staleBodies.empty() || !staleRigs.empty();
    const size_t retained = m_EntityBodies.size() + m_BoneRigs.size();
    if (removed || retained != ComponentManager::GetDenseEntities<PhysicsComponent>().size())
    {
        ComponentManager::ForEach<PhysicsComponent, TransformComponent>(
            [&](EntityID entity, PhysicsComponent& physics, TransformComponent&) {
                if (!physics.UsePhysics)
                {
                    return;
                }
                if (physics.UsePhysicsBone && ComponentManager::HasComponent<AnimationModelComponent>(entity))
                {
                    if (!m_BoneRigs.contains(entity))
                    {
                        CreateBoneRig(entity);
                    }
                }
                else if (!m_EntityBodies.contains(entity))
                {
                    CreateEntityBody(entity);
                }
            });
    }

    // The creation pass only inserts missing entries. If nothing was removed or added,
    // the backend set is unchanged, even if some attempted creations failed.
    if (!removed && retained == m_EntityBodies.size() + m_BoneRigs.size())
    {
        return;
    }
    m_ActiveEngineMask = 0;
    for (const auto& [entity, runtime] : m_EntityBodies)
    {
        m_ActiveEngineMask |= static_cast<uint8_t>(1u << EngineIndex(runtime.Engine));
    }
    for (const auto& [entity, rig] : m_BoneRigs)
    {
        m_ActiveEngineMask |= static_cast<uint8_t>(1u << EngineIndex(rig.Engine));
    }
}

void PhysicsSystem::SynchronizeKinematicBodies()
{
    for (const auto& [entity, runtime] : m_EntityBodies)
    {
        // OnFixedUpdate（固定ステップの直前に動くスクリプト）がコンポーネントを外すこともあるので確かめる
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            continue;
        }
        const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
        if (physics.BodyType != PhysicsBodyType::Kinematic)
        {
            continue;
        }
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        const PhysicsTransform pose = BuildColliderPose(physics, transform);
        if (IPhysicsBackend* backend = GetBackend(runtime.Engine))
        {
            backend->SetBodyTransform(runtime.Body, pose, false);
        }
    }

    for (const auto& [entity, rig] : m_BoneRigs)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            continue;
        }
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        AnimationModelResource* model = ModelManager::GetAnimModel(rig.ModelId);
        IPhysicsBackend* backend = GetBackend(rig.Engine);
        if (!model || !backend)
        {
            continue;
        }
        rig.Rig.SyncBodies(*backend, *model, transform);
    }
}

void PmxBoneRig::Destroy(IPhysicsBackend& backend)
{
    for (PhysicsJointHandle joint : m_Joints)
    {
        backend.DestroyJoint(joint);
    }
    for (const BodyRuntime& body : m_Bodies)
    {
        backend.DestroyBody(body.Body);
    }
    m_Joints.clear();
    m_Bodies.clear();
}

void PmxBoneRig::SyncBodies(IPhysicsBackend& backend, AnimationModelResource& model,
                            const TransformComponent& transform, bool reset) const
{
    const XMMATRIX entityWorld = BuildEntityWorld(transform);
    for (const BodyRuntime& body : m_Bodies)
    {
        if ((!reset && body.Operation != 0) || body.Body == kInvalidPhysicsBody)
        {
            continue;
        }
        XMFLOAT4X4 boneStored{};
        XMMATRIX bodyWorld = XMLoadFloat4x4(&body.Offset) * entityWorld;
        if (!body.BoneName.empty() && model.GetBoneGlobalTransform(body.BoneName, boneStored))
        {
            bodyWorld = XMLoadFloat4x4(&body.Offset) * XMLoadFloat4x4(&boneStored) * entityWorld;
        }
        else if (!reset || !body.BoneName.empty())
        {
            continue;
        }
        backend.SetBodyTransform(body.Body, DecomposePhysicsTransform(bodyWorld), reset);
    }
}

void PhysicsSystem::ApplySimulationResults()
{
    ++m_PoseApplySerial;
    for (const auto& [entity, runtime] : m_EntityBodies)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity) ||
            !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            continue;
        }
        const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
        if (physics.BodyType != PhysicsBodyType::Dynamic)
        {
            continue;
        }
        PhysicsTransform pose{};
        IPhysicsBackend* backend = GetBackend(runtime.Engine);
        if (backend && backend->GetBodyTransform(runtime.Body, pose))
        {
            auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            SetEntityFromBodyTransform(transform, physics, pose);
        }
    }

    for (const auto& [entity, rig] : m_BoneRigs)
    {
        if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<TransformComponent>(entity))
        {
            continue;
        }
        const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
        AnimationModelResource* model = ModelManager::GetAnimModel(rig.ModelId);
        IPhysicsBackend* backend = GetBackend(rig.Engine);
        if (!model || !backend)
        {
            continue;
        }
        rig.Rig.Apply(*backend, *model, transform);
    }
}

void PmxBoneRig::Apply(const IPhysicsBackend& backend, AnimationModelResource& model,
                       const TransformComponent& transform) const
{
    // エンティティの変換はリグ内で共通。動的ボディを取得できた時だけ逆行列を作る。
    std::optional<RigModelSpace> modelSpace;
    bool poseChanged = false;
    for (const BodyRuntime& body : m_Bodies)
    {
        if (body.Operation == 0 || body.Body == kInvalidPhysicsBody || body.BoneName.empty())
        {
            continue;
        }
        PhysicsTransform bodyPose{};
        if (!backend.GetBodyTransform(body.Body, bodyPose))
        {
            continue;
        }
        if (!modelSpace)
        {
            modelSpace.emplace(transform);
        }
        const XMMATRIX modelRigid = modelSpace->Convert(bodyPose);
        const XMMATRIX boneGlobal = XMLoadFloat4x4(&body.InverseOffset) * modelRigid;
        XMFLOAT4X4 stored{};
        XMStoreFloat4x4(&stored, boneGlobal);
        poseChanged |= model.SetBoneGlobalTransform(body.BoneName, stored, body.Operation == 2);
    }
    if (poseChanged)
    {
        model.CommitPhysicsPose();
    }
}

void PhysicsSystem::StepFixed(float fixedDeltaTime)
{
    SynchronizeKinematicBodies();
    for (size_t engineIndex = 0; engineIndex < m_Backends.size(); ++engineIndex)
    {
        auto& backend = m_Backends[engineIndex];
        const bool engineActive = (m_ActiveEngineMask & static_cast<uint8_t>(1u << engineIndex)) != 0;
        if (engineActive && backend && backend->IsAvailable())
        {
            backend->Step(fixedDeltaTime);
        }
    }
    CollectContactEvents();
}

void PhysicsSystem::CollectContactEvents()
{
    // 1) 各バックエンドが報告する「いま接触しているボディの組」を、エンティティの組へまとめる。
    //    同じエンティティの組を複数のボディ（PMX ボーンなど）がつないでいても 1 組として扱う。
    m_ContactScratch.clear();
    for (size_t engineIndex = 0; engineIndex < m_Backends.size(); ++engineIndex)
    {
        const auto& backend = m_Backends[engineIndex];
        const bool engineActive = (m_ActiveEngineMask & static_cast<uint8_t>(1u << engineIndex)) != 0;
        if (engineActive && backend && backend->IsAvailable())
        {
            backend->GetActiveContacts(m_ContactScratch);
        }
    }

    auto keyFor = [](const PhysicsContact& contact) {
        const EntityID a = EntityFromBodyUserData(contact.UserDataA);
        const EntityID b = EntityFromBodyUserData(contact.UserDataB);
        return ContactPairKey{min(a, b), max(a, b), contact.IsTrigger};
    };
    auto snapshotFor = [](const PhysicsContact& contact, const ContactPairKey& key) {
        PhysicsContactEvent snapshot{};
        snapshot.EntityA = key.First;
        snapshot.EntityB = key.Second;
        snapshot.IsTrigger = key.IsTrigger;
        snapshot.Point = contact.Point;
        snapshot.Normal = contact.Normal;
        // B -> A in canonical entity order, even if the backend reported the pair in reverse.
        if (EntityFromBodyUserData(contact.UserDataA) != key.First)
        {
            snapshot.Normal = {-contact.Normal.x, -contact.Normal.y, -contact.Normal.z};
        }
        return snapshot;
    };

    // Prepare all allocations before changing the published pairs. Even an empty MSVC map allocates a
    // sentinel, so create the staging map only when an actual new entity pair appears.
    std::optional<decltype(m_TouchingPairs)> entering;
    size_t incoming = 0;
    bool hasStay = false;
    for (const auto& contact : m_ContactScratch)
    {
        const auto key = keyFor(contact);
        if (key.First == key.Second)
        {
            continue;
        }
        if (m_TouchingPairs.contains(key))
        {
            hasStay = true;
            continue;
        }
        if (!entering)
        {
            entering.emplace();
        }
        // Count distinct insertions here. MSVC /O2 can speculatively read size() from a disengaged optional.
        if (entering->try_emplace(key, snapshotFor(contact, key)).second)
        {
            ++incoming;
        }
    }

    // Exactly one event per key in the union, even for an Exit. Grow geometrically if nobody drains it.
    constexpr size_t kMaxPendingEvents = 65536;
    size_t exits = m_TouchingPairs.size();
    const size_t required = min(kMaxPendingEvents, m_PendingContactEvents.size() + exits + incoming);
    const size_t capacity = m_PendingContactEvents.capacity();
    if (required > capacity)
    {
        m_PendingContactEvents.reserve(min(kMaxPendingEvents, max(required, capacity + capacity / 2)));
    }

    // No callbacks or allocations below. Scripts expect sorted Enter/Stay first, then sorted Exit.
    auto pushEvent = [this](const PhysicsContactEvent& event) {
        if (m_PendingContactEvents.size() < kMaxPendingEvents)
        {
            m_PendingContactEvents.push_back(event);
        }
    };
    if (!hasStay)
    {
        // Disjoint sets need neither a second lookup per sample nor a merge of two unrelated trees.
        if (entering)
        {
            for (const auto& [key, snapshot] : *entering)
            {
                pushEvent(snapshot);
            }
        }
        for (auto& [key, previous] : m_TouchingPairs)
        {
            previous.Phase = PhysicsContactPhase::Exit;
            pushEvent(previous);
        }
        m_TouchingPairs.clear();
        if (entering)
        {
            m_TouchingPairs.swap(*entering);
        }
        return;
    }

    // Old pairs that are not reported retain their last point for Exit.
    for (auto& [key, snapshot] : m_TouchingPairs)
    {
        snapshot.Phase = PhysicsContactPhase::Exit;
    }
    for (const auto& contact : m_ContactScratch)
    {
        if (exits == 0)
        {
            break;
        }
        const auto key = keyFor(contact);
        const auto it = m_TouchingPairs.find(key);
        if (it != m_TouchingPairs.end() && it->second.Phase == PhysicsContactPhase::Exit)
        {
            // First sample wins, including contacts shared by multiple bones of the same entity.
            it->second = snapshotFor(contact, key);
            it->second.Phase = PhysicsContactPhase::Stay;
            --exits;
        }
    }
    if (entering)
    {
        // Same allocator and integral key comparator: merge only relinks existing nodes.
        m_TouchingPairs.merge(*entering);
    }

    for (auto& [key, snapshot] : m_TouchingPairs)
    {
        if (snapshot.Phase != PhysicsContactPhase::Exit)
        {
            pushEvent(snapshot);
            snapshot.Phase = PhysicsContactPhase::Enter; // Preserve GetTouchingPairs' unphased snapshots.
        }
    }
    if (exits != 0)
    {
        for (auto it = m_TouchingPairs.begin(); it != m_TouchingPairs.end();)
        {
            if (it->second.Phase == PhysicsContactPhase::Exit)
            {
                pushEvent(it->second);
                it = m_TouchingPairs.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
}

void PhysicsSystem::TakeContactEvents(vector<PhysicsContactEvent>& outEvents)
{
    outEvents.clear();
    outEvents.swap(m_PendingContactEvents);
}

void PhysicsSystem::Update()
{
    if (!ProjectManager::IsPlaying())
    {
        if (!m_EntityBodies.empty() || !m_BoneRigs.empty())
        {
            ClearRuntime();
        }
        m_PlaySession = ProjectManager::GetPlaySession();
        return;
    }
    if (m_PlaySession != ProjectManager::GetPlaySession())
    {
        ClearRuntime();
        m_PlaySession = ProjectManager::GetPlaySession();
        for (auto& backend : m_Backends)
        {
            if (backend && backend->IsAvailable())
            {
                backend->SetGravity(m_Settings.Gravity);
            }
        }
    }
    SynchronizeRuntimeObjects();
    if (ProjectManager::IsPaused())
    {
        m_LastSubStepCount = 0;
        return;
    }

    const float fixedDelta = clamp(m_Settings.FixedTimeStep, 1.0f / 1000.0f, 1.0f);
    const int maxSubSteps = clamp(m_Settings.MaxSubSteps, 1, 32);
    const double frameDelta = min(static_cast<double>(World::GetRawDeltaTime() * max(m_Settings.TimeScale, 0.0f)),
                                  static_cast<double>(max(m_Settings.MaxAccumulatedTime, fixedDelta)));
    m_Accumulator =
        min(m_Accumulator + frameDelta, static_cast<double>(max(m_Settings.MaxAccumulatedTime, fixedDelta)));
    m_LastSubStepCount = 0;
    while (m_Accumulator + 1.0e-9 >= fixedDelta && m_LastSubStepCount < maxSubSteps)
    {
        if (m_FixedUpdateListener)
        {
            m_FixedUpdateListener(fixedDelta);
        }
        StepFixed(fixedDelta);
        m_Accumulator -= fixedDelta;
        ++m_LastSubStepCount;
    }
    if (m_LastSubStepCount == maxSubSteps && m_Accumulator >= fixedDelta)
    {
        m_Accumulator = fmod(m_Accumulator, static_cast<double>(fixedDelta));
    }

    ApplySimulationResults();
}

bool PhysicsSystem::IsBackendAvailable(PhysicsEngine engine) const
{
    const IPhysicsBackend* backend = GetBackend(engine);
    return backend && backend->IsAvailable();
}

const char* PhysicsSystem::GetBackendName(PhysicsEngine engine) const
{
    const IPhysicsBackend* backend = GetBackend(engine);
    if (backend)
    {
        return backend->GetName();
    }
    return "Unavailable";
}

size_t PmxBoneRig::BodyCount() const
{
    return static_cast<size_t>(count_if(m_Bodies.begin(), m_Bodies.end(), [](const BodyRuntime& body) {
        return body.Body != kInvalidPhysicsBody;
    }));
}

size_t PhysicsSystem::GetBoneBodyCount() const
{
    size_t count = 0;
    for (const auto& [entity, rig] : m_BoneRigs)
    {
        count += rig.Rig.BodyCount();
    }
    return count;
}

size_t PhysicsSystem::GetBoneJointCount() const
{
    size_t count = 0;
    for (const auto& [entity, rig] : m_BoneRigs)
    {
        count += rig.Rig.JointCount();
    }
    return count;
}

void PhysicsSystem::SetGravity(const XMFLOAT3& gravity)
{
    m_Settings.Gravity = gravity;
    for (auto& backend : m_Backends)
    {
        if (backend && backend->IsAvailable())
        {
            backend->SetGravity(m_Settings.Gravity);
        }
    }
}

void PhysicsSystem::ResetSimulation()
{
    ClearRuntime();
    m_PlaySession = 0;
}

bool PhysicsSystem::GetRuntimeVelocity(EntityID entity, XMFLOAT3& linear, XMFLOAT3& angular) const
{
    const auto it = m_EntityBodies.find(entity);
    if (it == m_EntityBodies.end()) return false;
    const auto* backend = GetBackend(it->second.Engine);
    return backend && backend->GetBodyVelocity(it->second.Body, linear, angular);
}

void PhysicsSystem::ApplyRuntimeVelocity(EntityID entity,
                                         const DirectX::XMFLOAT3& linearVelocity,
                                         const DirectX::XMFLOAT3& angularVelocity)
{
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity))
    {
        return;
    }

    auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
    const auto bodyIt = m_EntityBodies.find(entity);
    const auto* transform = bodyIt != m_EntityBodies.end() && ComponentManager::HasComponent<TransformComponent>(entity)
                                ? &ComponentManager::GetComponentUnchecked<TransformComponent>(entity)
                                : nullptr;
    // A live velocity write must not acknowledge pending scale or other body settings.
    const bool settingsCurrent = transform && bodyIt->second.SettingsHash == GetSettingsHash(physics, *transform);
    physics.Velocity = linearVelocity;
    physics.AngularVelocity = angularVelocity;

    if (bodyIt == m_EntityBodies.end())
    {
        return;
    }

    if (IPhysicsBackend* backend = GetBackend(bodyIt->second.Engine))
    {
        backend->SetBodyVelocity(bodyIt->second.Body, linearVelocity, angularVelocity);
        if (settingsCurrent)
        {
            bodyIt->second.SettingsHash = GetSettingsHash(physics, *transform);
        }
    }
}

void PhysicsSystem::SyncRuntimeBodyTransform(EntityID entity)
{
    if (!Registry::IsAlive(entity) || !ComponentManager::HasComponent<PhysicsComponent>(entity) ||
        !ComponentManager::HasComponent<TransformComponent>(entity))
    {
        return;
    }

    auto bodyIt = m_EntityBodies.find(entity);
    if (bodyIt == m_EntityBodies.end())
    {
        return;
    }

    const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
    const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
    if (IPhysicsBackend* backend = GetBackend(bodyIt->second.Engine))
    {
        const PhysicsTransform pose = BuildColliderPose(physics, transform);
        backend->SetBodyTransform(bodyIt->second.Body, pose, true);
    }
}
