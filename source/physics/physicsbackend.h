#pragma once

#include "physicscomponent.h"
#include "colliderwire.h"
#include <DirectXMath.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

using PhysicsBodyHandle = uint64_t;
using PhysicsJointHandle = uint64_t;
static constexpr PhysicsBodyHandle kInvalidPhysicsBody = 0;
static constexpr PhysicsJointHandle kInvalidPhysicsJoint = 0;

struct PhysicsTransform
{
    DirectX::XMFLOAT3 Position = {0.0f, 0.0f, 0.0f};
    DirectX::XMFLOAT4 Rotation = {0.0f, 0.0f, 0.0f, 1.0f};
};

struct PhysicsBodyDesc
{
    PhysicsBodyType BodyType = PhysicsBodyType::Dynamic;
    PhysicsShape Shape = PhysicsShape::Box;
    PhysicsTransform Transform{};
    DirectX::XMFLOAT3 HalfExtent = {0.5f, 0.5f, 0.5f};
    float Radius = 0.5f;
    float Height = 1.0f;

    vector<DirectX::XMFLOAT3> MeshVertices{};
    float Mass = 1.0f;
    float Friction = 0.5f;
    float Restitution = 0.0f;
    float LinearDamping = 0.05f;
    float AngularDamping = 0.05f;
    float GravityFactor = 1.0f;
    bool ContinuousCollision = false;
    bool AllowSleeping = true;
    // トリガー（Unity の Is Trigger）：押し返しはせず、重なりだけを接触として報告する
    bool IsTrigger = false;
    uint16_t CollisionLayer = 0;
    uint16_t CollisionMask = 0xffff;
    uint64_t UserData = 0;
};

// Mesh collider debug geometry in body-local coordinates; the fallback box is explicit.
struct PhysicsMeshDebugWire
{
    std::vector<DirectX::XMFLOAT3> Positions;
    std::vector<ColliderWire::Edge> Edges;
    std::optional<DirectX::XMFLOAT3> BoxHalfExtent;
};

// いま接触（トリガーなら重なり）している 2 つのボディ。物理ステップ後にバックエンドが報告する。
struct PhysicsContact
{
    uint64_t UserDataA = 0;
    uint64_t UserDataB = 0;
    DirectX::XMFLOAT3 Point = {0.0f, 0.0f, 0.0f};  // ワールド座標の代表接触点
    DirectX::XMFLOAT3 Normal = {0.0f, 1.0f, 0.0f}; // B から A へ向かう単位法線（A を押し出す向き）
    bool IsTrigger = false;                        // どちらかがトリガー
};

struct PhysicsJointDesc
{
    PhysicsBodyHandle BodyA = kInvalidPhysicsBody;
    PhysicsBodyHandle BodyB = kInvalidPhysicsBody;
    PhysicsTransform Frame{};
    DirectX::XMFLOAT3 LinearLimitMin{};
    DirectX::XMFLOAT3 LinearLimitMax{};
    DirectX::XMFLOAT3 AngularLimitMin{};
    DirectX::XMFLOAT3 AngularLimitMax{};
    DirectX::XMFLOAT3 LinearSpring{};
    DirectX::XMFLOAT3 AngularSpring{};
};

class IPhysicsBackend
{
  public:
    virtual ~IPhysicsBackend() = default;
    virtual const char* GetName() const = 0;
    virtual bool Init() = 0;
    virtual void Shutdown() = 0;
    virtual bool IsAvailable() const = 0;
    virtual void SetGravity(const DirectX::XMFLOAT3& gravity) = 0;
    virtual void Step(float fixedDeltaTime) = 0;

    virtual PhysicsBodyHandle CreateBody(const PhysicsBodyDesc& desc) = 0;
    virtual void DestroyBody(PhysicsBodyHandle body) = 0;
    virtual PhysicsMeshDebugWire BuildMeshDebugWire(const PhysicsBodyDesc& desc) const
    {
        PhysicsMeshDebugWire wire;
        wire.BoxHalfExtent = desc.HalfExtent;
        return wire;
    }
    virtual PhysicsMeshDebugWire ReadMeshDebugWire(PhysicsBodyHandle body) const = 0;
    virtual bool GetBodyTransform(PhysicsBodyHandle body, PhysicsTransform& transform) const = 0;
    virtual void SetBodyTransform(PhysicsBodyHandle body, const PhysicsTransform& transform, bool activate) = 0;
    virtual bool GetBodyVelocity(PhysicsBodyHandle body, DirectX::XMFLOAT3& linear,
                                 DirectX::XMFLOAT3& angular) const = 0;
    virtual void SetBodyVelocity(PhysicsBodyHandle body, const DirectX::XMFLOAT3& linearVelocity,
                                 const DirectX::XMFLOAT3& angularVelocity) = 0;

    virtual PhysicsJointHandle CreateJoint(const PhysicsJointDesc& desc) = 0;
    virtual void DestroyJoint(PhysicsJointHandle joint) = 0;

    // 直前の Step の後で接触しているボディの組を outContacts の末尾へ追加する（1 組につき 1 件）。
    // 眠っているボディ同士の接触も、離れるまでは報告し続ける。
    virtual void GetActiveContacts(vector<PhysicsContact>& outContacts) const = 0;
};

unique_ptr<IPhysicsBackend> CreateBulletPhysicsBackend();
unique_ptr<IPhysicsBackend> CreateJoltPhysicsBackend();
unique_ptr<IPhysicsBackend> CreatePhysXPhysicsBackend();
