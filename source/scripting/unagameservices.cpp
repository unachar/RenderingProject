#include "pch.h"
#include "unagameservices.h"
#include "componentmanager.h"
#include "scenehierarchy.h"
#include "systemmanager.h"
#include "physicssystem.h"
#include "transformmath.h"
#include "../audio/xaudiomusicplayer.h"
#include <algorithm>
#include <cfloat>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <optional>
#include <random>

using namespace DirectX;

namespace Una::GameServices
{
    namespace
    {
        // ---- セッション状態 ----
        struct PendingDestroy
        {
            Registry::EntityRef Target;
            float RemainingSeconds = 0.0f;
        };

        int32_t s_FrameCount = 0;
        std::vector<PendingDestroy> s_PendingDestroys;
        std::optional<XMFLOAT3> s_GravityBeforeScript; // スクリプトが重力を変えたときだけ値を持つ
        RaycastHit s_LastRaycastHit;

        const auto s_StartupTime = std::chrono::steady_clock::now();

        std::mt19937& RandomEngine()
        {
            static std::mt19937 engine{std::random_device{}()};
            return engine;
        }

        // ---- コライダー形状（ワールド空間） ----
        // Box と Mesh は「ローカル空間の箱」として、Sphere と Capsule はワールド空間の形で扱う。
        enum class ColliderKind
        {
            LocalBox,
            Sphere,
            Capsule,
        };

        struct ColliderShape
        {
            ColliderKind Kind = ColliderKind::LocalBox;
            XMMATRIX World = XMMatrixIdentity(); // LocalBox 用：Entity のワールド行列
            XMFLOAT3 LocalCenter = {0.0f, 0.0f, 0.0f};
            XMFLOAT3 LocalHalfExtent = {0.5f, 0.5f, 0.5f};
            XMFLOAT3 SegmentA = {0.0f, 0.0f, 0.0f}; // Sphere は A のみ使う
            XMFLOAT3 SegmentB = {0.0f, 0.0f, 0.0f};
            float Radius = 0.5f;
        };

        float MaxAbsScaleXZ(const TransformComponent& transform)
        {
            return (std::max)(std::fabs(transform.Scale.x), std::fabs(transform.Scale.z));
        }

        // 物理バックエンドが剛体を作るときと同じ寸法の解釈で、Entity のコライダーを組み立てる
        ColliderShape BuildColliderShape(EntityID entity, const PhysicsComponent& physics,
                                         const TransformComponent& transform)
        {
            ColliderShape shape;
            shape.World = TransformMath::World(transform);
            const XMVECTOR worldCenter = XMVector3TransformCoord(XMLoadFloat3(&physics.ColliderCenter), shape.World);

            switch (physics.Shape)
            {
                case PhysicsShape::Sphere:
                    shape.Kind = ColliderKind::Sphere;
                    XMStoreFloat3(&shape.SegmentA, worldCenter);
                    shape.SegmentB = shape.SegmentA;
                    shape.Radius = (std::max)(physics.SphereRadius * MaxAbsScaleXZ(transform), 0.001f);
                    return shape;

                case PhysicsShape::Capsule: {
                    // CapsuleHeight は半球を除いた円柱部分の長さ（Bullet / Jolt と同じ）
                    shape.Kind = ColliderKind::Capsule;
                    shape.Radius = (std::max)(physics.CapsuleRadius * MaxAbsScaleXZ(transform), 0.001f);
                    const float halfHeight = (std::max)(physics.CapsuleHeight * std::fabs(transform.Scale.y), 0.001f) * 0.5f;
                    const XMVECTOR up = XMVector3Normalize(
                        XMVector3TransformNormal(XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f), TransformMath::RotationXYZ(transform.Rotation)));
                    XMStoreFloat3(&shape.SegmentA, worldCenter - up * halfHeight);
                    XMStoreFloat3(&shape.SegmentB, worldCenter + up * halfHeight);
                    return shape;
                }

                case PhysicsShape::Mesh:
                    // メッシュコライダーはモデルのローカル AABB で近似する
                    if (ComponentManager::HasComponent<AABBComponent>(entity))
                    {
                        const auto& bounds = ComponentManager::GetComponentUnchecked<AABBComponent>(entity);
                        shape.Kind = ColliderKind::LocalBox;
                        shape.LocalCenter = bounds.Center;
                        shape.LocalHalfExtent = bounds.Extents;
                        return shape;
                    }
                    break;

                default:
                    break;
            }

            shape.Kind = ColliderKind::LocalBox;
            shape.LocalCenter = physics.ColliderCenter;
            shape.LocalHalfExtent = {std::fabs(physics.ColliderSize.x) * 0.5f, std::fabs(physics.ColliderSize.y) * 0.5f,
                                     std::fabs(physics.ColliderSize.z) * 0.5f};
            return shape;
        }

        bool IsQueryTarget(EntityID entity, uint32_t layerMask, EntityID ignoreEntity)
        {
            if (entity == ignoreEntity || !Registry::IsAlive(entity) ||
                !ComponentManager::HasComponent<TransformComponent>(entity))
            {
                return false;
            }
            const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
            if (!physics.UsePhysics)
            {
                return false;
            }
            const uint32_t layerBit = 1u << (physics.CollisionLayer & 15u);
            return (layerMask & layerBit) != 0;
        }

        // ---- レイと形状の交差（t はレイ方向が正規化されている前提での距離） ----
        std::optional<float> IntersectRaySphere(FXMVECTOR origin, FXMVECTOR direction, FXMVECTOR center, float radius)
        {
            const XMVECTOR toOrigin = origin - center;
            const float b = XMVectorGetX(XMVector3Dot(toOrigin, direction));
            const float c = XMVectorGetX(XMVector3Dot(toOrigin, toOrigin)) - radius * radius;
            const float discriminant = b * b - c;
            if (discriminant < 0.0f)
            {
                return std::nullopt;
            }
            const float sqrtDisc = std::sqrt(discriminant);
            float t = -b - sqrtDisc;
            if (t < 0.0f)
            {
                t = -b + sqrtDisc; // 球の内側から撃った場合は出口
            }
            if (t < 0.0f)
            {
                return std::nullopt;
            }
            return t;
        }

        std::optional<float> IntersectRayCapsule(FXMVECTOR origin, FXMVECTOR direction, FXMVECTOR a, GXMVECTOR b,
                                                 float radius)
        {
            std::optional<float> nearest;
            const auto keepNearest = [&nearest](std::optional<float> t) {
                if (t && (!nearest || *t < *nearest))
                {
                    nearest = t;
                }
            };

            // 円柱の胴体部分
            const XMVECTOR axis = b - a;
            const XMVECTOR toOrigin = origin - a;
            const float axisLenSq = XMVectorGetX(XMVector3Dot(axis, axis));
            const float axisDotDir = XMVectorGetX(XMVector3Dot(axis, direction));
            const float axisDotOrigin = XMVectorGetX(XMVector3Dot(axis, toOrigin));
            const float qa = axisLenSq - axisDotDir * axisDotDir;
            if (qa > 1.0e-8f)
            {
                const float qb = axisLenSq * XMVectorGetX(XMVector3Dot(toOrigin, direction)) - axisDotOrigin * axisDotDir;
                const float qc = axisLenSq * XMVectorGetX(XMVector3Dot(toOrigin, toOrigin)) -
                                 axisDotOrigin * axisDotOrigin - radius * radius * axisLenSq;
                const float discriminant = qb * qb - qa * qc;
                if (discriminant >= 0.0f)
                {
                    const float t = (-qb - std::sqrt(discriminant)) / qa;
                    const float alongAxis = axisDotOrigin + t * axisDotDir;
                    if (t >= 0.0f && alongAxis > 0.0f && alongAxis < axisLenSq)
                    {
                        keepNearest(t);
                    }
                }
            }

            // 両端の半球
            keepNearest(IntersectRaySphere(origin, direction, a, radius));
            keepNearest(IntersectRaySphere(origin, direction, b, radius));
            return nearest;
        }

        // ローカル空間の箱に対するスラブ法。outLocalNormal は当たった面の法線
        std::optional<float> IntersectRayLocalBox(const XMFLOAT3& origin, const XMFLOAT3& direction,
                                                  const XMFLOAT3& center, const XMFLOAT3& halfExtent,
                                                  XMFLOAT3& outLocalNormal)
        {
            const float o[3] = {origin.x - center.x, origin.y - center.y, origin.z - center.z};
            const float d[3] = {direction.x, direction.y, direction.z};
            const float h[3] = {halfExtent.x, halfExtent.y, halfExtent.z};

            float tEnter = -FLT_MAX;
            float tExit = FLT_MAX;
            int enterAxis = 0;
            float enterSign = 1.0f;
            for (int axis = 0; axis < 3; ++axis)
            {
                if (std::fabs(d[axis]) < 1.0e-12f)
                {
                    if (o[axis] < -h[axis] || o[axis] > h[axis])
                    {
                        return std::nullopt; // 平行で、箱の外側を通る
                    }
                    continue;
                }
                float tNear = (-h[axis] - o[axis]) / d[axis];
                float tFar = (h[axis] - o[axis]) / d[axis];
                float sign = -1.0f; // tNear 側の面（-h）の外向き法線
                if (tNear > tFar)
                {
                    std::swap(tNear, tFar);
                    sign = 1.0f;
                }
                if (tNear > tEnter)
                {
                    tEnter = tNear;
                    enterAxis = axis;
                    enterSign = sign;
                }
                tExit = (std::min)(tExit, tFar);
                if (tEnter > tExit)
                {
                    return std::nullopt;
                }
            }
            if (tExit < 0.0f)
            {
                return std::nullopt;
            }

            float local[3] = {0.0f, 0.0f, 0.0f};
            local[enterAxis] = enterSign;
            outLocalNormal = {local[0], local[1], local[2]};
            return (std::max)(tEnter, 0.0f); // 箱の内側から撃った場合は始点で当たり扱い
        }

        bool IntersectRayCollider(const ColliderShape& shape, FXMVECTOR origin, FXMVECTOR direction,
                                  RaycastHit& outHit)
        {
            if (shape.Kind == ColliderKind::LocalBox)
            {
                XMVECTOR determinant{};
                const XMMATRIX inverseWorld = XMMatrixInverse(&determinant, shape.World);
                if (std::fabs(XMVectorGetX(determinant)) < 1.0e-12f)
                {
                    return false;
                }
                XMFLOAT3 localOrigin{};
                XMFLOAT3 localDirection{};
                XMStoreFloat3(&localOrigin, XMVector3TransformCoord(origin, inverseWorld));
                XMStoreFloat3(&localDirection, XMVector3TransformNormal(direction, inverseWorld));
                XMFLOAT3 localNormal{};
                const auto localT =
                    IntersectRayLocalBox(localOrigin, localDirection, shape.LocalCenter, shape.LocalHalfExtent, localNormal);
                if (!localT)
                {
                    return false;
                }
                // ローカルの当たり位置をワールドへ戻して距離を測る（非一様スケールでも正しい距離になる）
                const XMVECTOR localHit = XMLoadFloat3(&localOrigin) + XMLoadFloat3(&localDirection) * (*localT);
                const XMVECTOR worldHit = XMVector3TransformCoord(localHit, shape.World);
                // 法線は逆転置行列で変換する
                const XMVECTOR worldNormal = XMVector3Normalize(
                    XMVector3TransformNormal(XMLoadFloat3(&localNormal), XMMatrixTranspose(inverseWorld)));
                XMStoreFloat3(&outHit.Point, worldHit);
                XMStoreFloat3(&outHit.Normal, worldNormal);
                outHit.Distance = XMVectorGetX(XMVector3Length(worldHit - origin));
                return true;
            }

            const XMVECTOR a = XMLoadFloat3(&shape.SegmentA);
            const XMVECTOR b = XMLoadFloat3(&shape.SegmentB);
            const std::optional<float> t = shape.Kind == ColliderKind::Sphere
                                               ? IntersectRaySphere(origin, direction, a, shape.Radius)
                                               : IntersectRayCapsule(origin, direction, a, b, shape.Radius);
            if (!t)
            {
                return false;
            }
            const XMVECTOR hit = origin + direction * (*t);
            // 法線：軸（球なら中心）上の最も近い点から当たり位置へ向かう方向
            const XMVECTOR axis = b - a;
            const float axisLenSq = XMVectorGetX(XMVector3Dot(axis, axis));
            float along = 0.0f;
            if (axisLenSq > 1.0e-12f)
            {
                along = std::clamp(XMVectorGetX(XMVector3Dot(hit - a, axis)) / axisLenSq, 0.0f, 1.0f);
            }
            const XMVECTOR closestOnAxis = a + axis * along;
            XMStoreFloat3(&outHit.Point, hit);
            XMStoreFloat3(&outHit.Normal, XMVector3Normalize(hit - closestOnAxis));
            outHit.Distance = *t;
            return true;
        }

        // 点からコライダーまでの距離（内側なら 0）
        float DistanceToCollider(const ColliderShape& shape, FXMVECTOR point)
        {
            if (shape.Kind == ColliderKind::LocalBox)
            {
                XMVECTOR determinant{};
                const XMMATRIX inverseWorld = XMMatrixInverse(&determinant, shape.World);
                XMFLOAT3 local{};
                XMStoreFloat3(&local, XMVector3TransformCoord(point, inverseWorld));
                const XMFLOAT3 clamped = {
                    std::clamp(local.x, shape.LocalCenter.x - shape.LocalHalfExtent.x,
                               shape.LocalCenter.x + shape.LocalHalfExtent.x),
                    std::clamp(local.y, shape.LocalCenter.y - shape.LocalHalfExtent.y,
                               shape.LocalCenter.y + shape.LocalHalfExtent.y),
                    std::clamp(local.z, shape.LocalCenter.z - shape.LocalHalfExtent.z,
                               shape.LocalCenter.z + shape.LocalHalfExtent.z)};
                const XMVECTOR closestWorld = XMVector3TransformCoord(XMLoadFloat3(&clamped), shape.World);
                return XMVectorGetX(XMVector3Length(point - closestWorld));
            }

            const XMVECTOR a = XMLoadFloat3(&shape.SegmentA);
            const XMVECTOR axis = XMLoadFloat3(&shape.SegmentB) - a;
            const float axisLenSq = XMVectorGetX(XMVector3Dot(axis, axis));
            float along = 0.0f;
            if (axisLenSq > 1.0e-12f)
            {
                along = std::clamp(XMVectorGetX(XMVector3Dot(point - a, axis)) / axisLenSq, 0.0f, 1.0f);
            }
            const float toAxis = XMVectorGetX(XMVector3Length(point - (a + axis * along)));
            return (std::max)(toAxis - shape.Radius, 0.0f);
        }

        // ---- Audio ----
        constexpr size_t kMaxOneShotVoices = 16;

        struct AudioState
        {
            // 各プレイヤーは XAudio2 エンジンを持つので、使い回して作り直しを避ける
            std::vector<std::unique_ptr<LiveMusic::XAudioMusicPlayer>> OneShots;
            std::unique_ptr<LiveMusic::XAudioMusicPlayer> Music;
            bool MusicLoop = false;
        };

        AudioState& Audio()
        {
            static AudioState state;
            return state;
        }

        // "asset/..." の作業フォルダ相対パスを基本とし、"asset/" を省いた書き方も受け付ける
        std::string ResolveAudioPath(const std::string& path)
        {
            std::error_code error;
            if (std::filesystem::exists(std::filesystem::u8path(path), error))
            {
                return path;
            }
            const std::string underAsset = "asset/" + path;
            if (std::filesystem::exists(std::filesystem::u8path(underAsset), error))
            {
                return underAsset;
            }
            return path;
        }

        LiveMusic::XAudioMusicPlayer* AcquireOneShotPlayer()
        {
            AudioState& audio = Audio();
            for (auto& player : audio.OneShots)
            {
                if (!player->IsPlaying())
                {
                    return player.get();
                }
            }
            if (audio.OneShots.size() < kMaxOneShotVoices)
            {
                audio.OneShots.push_back(std::make_unique<LiveMusic::XAudioMusicPlayer>());
                return audio.OneShots.back().get();
            }
            return nullptr; // 同時発音数の上限
        }
    }

    // ============================================================================
    // 再生セッション
    // ============================================================================
    void ResetPlaySession()
    {
        s_FrameCount = 0;
        s_PendingDestroys.clear();
        s_LastRaycastHit = {};
        StopAllAudio();
        if (s_GravityBeforeScript)
        {
            if (PhysicsSystem* physicsSystem = SystemManager::GetSystem<PhysicsSystem>())
            {
                physicsSystem->SetGravity(*s_GravityBeforeScript);
            }
            s_GravityBeforeScript.reset();
        }
    }

    void AdvanceFrame(float deltaTime)
    {
        ++s_FrameCount;

        // 期限の来た遅延破棄を実行する（破棄中に予約が増えても安全なように、先に取り出す）
        std::vector<Registry::EntityRef> expired;
        size_t pendingCount = 0;
        for (auto& request : s_PendingDestroys)
        {
            if (!Registry::IsCurrent(request.Target))
            {
                continue;
            }
            request.RemainingSeconds -= deltaTime;
            if (request.RemainingSeconds <= 0.0f)
            {
                expired.push_back(request.Target);
            }
            else
            {
                s_PendingDestroys[pendingCount++] = request;
            }
        }
        s_PendingDestroys.resize(pendingCount);
        for (const auto& target : expired)
        {
            // 先行する破棄で ID が再利用されていても、新しい Entity には触れない。
            if (Registry::IsCurrent(target))
            {
                World::DestroyEntity(Entity(target.Id));
            }
        }

        // ループ指定の BGM が最後まで鳴ったら先頭から再生し直す
        AudioState& audio = Audio();
        if (audio.Music && audio.MusicLoop && audio.Music->Loaded() && !audio.Music->IsPlaying())
        {
            audio.Music->Seek(0.0);
            audio.Music->Play();
        }
    }

    // ============================================================================
    // Time
    // ============================================================================
    int32_t GetFrameCount()
    {
        return s_FrameCount;
    }

    float GetRealtimeSinceStartup()
    {
        const auto elapsed = std::chrono::steady_clock::now() - s_StartupTime;
        return std::chrono::duration<float>(elapsed).count();
    }

    // ============================================================================
    // Random
    // ============================================================================
    float RandomValue()
    {
        return std::uniform_real_distribution<float>(0.0f, 1.0f)(RandomEngine());
    }

    float RandomRange(float minValue, float maxValue)
    {
        if (minValue > maxValue)
        {
            std::swap(minValue, maxValue);
        }
        return std::uniform_real_distribution<float>(minValue, maxValue)(RandomEngine());
    }

    int32_t RandomRangeInt(int32_t minValue, int32_t maxValue)
    {
        if (maxValue <= minValue)
        {
            return minValue; // Unity と同じく、範囲が空なら min を返す
        }
        return std::uniform_int_distribution<int32_t>(minValue, maxValue - 1)(RandomEngine());
    }

    XMFLOAT3 RandomOnUnitSphere()
    {
        // 一様な球面上の点：z を [-1,1]、方位角を [0,2π) で一様に選ぶ
        const float z = RandomRange(-1.0f, 1.0f);
        const float azimuth = RandomRange(0.0f, XM_2PI);
        const float ring = std::sqrt((std::max)(1.0f - z * z, 0.0f));
        return {ring * std::cos(azimuth), ring * std::sin(azimuth), z};
    }

    XMFLOAT3 RandomInsideUnitSphere()
    {
        const XMFLOAT3 direction = RandomOnUnitSphere();
        const float radius = std::cbrt(RandomValue()); // 体積で一様にするため立方根
        return {direction.x * radius, direction.y * radius, direction.z * radius};
    }

    XMFLOAT2 RandomInsideUnitCircle()
    {
        const float angle = RandomRange(0.0f, XM_2PI);
        const float radius = std::sqrt(RandomValue()); // 面積で一様にするため平方根
        return {radius * std::cos(angle), radius * std::sin(angle)};
    }

    void SetRandomSeed(int32_t seed)
    {
        RandomEngine().seed(static_cast<uint32_t>(seed));
    }

    // ============================================================================
    // Entity
    // ============================================================================
    void DestroyEntityAfter(EntityID entity, float delaySeconds)
    {
        const auto target = Registry::GetEntityRef(entity);
        if (target.Id == g_kINVALID_ENTITY)
        {
            return;
        }
        s_PendingDestroys.push_back({target, (std::max)(delaySeconds, 0.0f)});
    }

    template <typename Visitor>
    static void ForEachDirectChild(EntityID parent, Visitor&& visit)
    {
        if (!SceneHierarchy::HasTransform(parent))
        {
            return;
        }
        // The visitor only reads scene state. The parent's validity cannot change mid-query.
        ComponentManager::ForEachComponent<TransformComponent>([&](EntityID entity, const TransformComponent& transform) {
            if (transform.Parent == parent && SceneHierarchy::HasTransform(entity))
            {
                visit(entity);
            }
        });
    }

    std::vector<EntityID> GetChildren(EntityID parent)
    {
        std::vector<EntityID> children;
        ForEachDirectChild(parent, [&](EntityID entity) { children.push_back(entity); });
        std::sort(children.begin(), children.end());
        return children;
    }

    int32_t GetChildCount(EntityID parent)
    {
        int32_t count = 0;
        ForEachDirectChild(parent, [&](EntityID) { ++count; });
        return count;
    }

    EntityID GetChild(EntityID parent, int32_t index)
    {
        if (index < 0 || static_cast<size_t>(index) >= ComponentManager::GetDenseEntities<TransformComponent>().size())
        {
            return g_kINVALID_ENTITY;
        }
        if (index == 0)
        {
            EntityID first = g_kINVALID_ENTITY;
            ForEachDirectChild(parent, [&](EntityID entity) { first = (std::min)(first, entity); });
            return first;
        }
        std::vector<EntityID> children;
        ForEachDirectChild(parent, [&](EntityID entity) { children.push_back(entity); });
        if (static_cast<size_t>(index) >= children.size())
        {
            return g_kINVALID_ENTITY;
        }
        auto nth = children.begin() + index;
        std::nth_element(children.begin(), nth, children.end());
        return *nth;
    }

    EntityID FindChildByName(EntityID parent, const std::string& name)
    {
        // Keep the lowest matching ID, just as a name query over sorted children would.
        EntityID match = g_kINVALID_ENTITY;
        ForEachDirectChild(parent, [&](EntityID entity) {
            if (entity < match && World::GetEntityName(entity) == name)
            {
                match = entity;
            }
        });
        return match;
    }

    // ============================================================================
    // Physics
    // ============================================================================
    bool Raycast(const XMFLOAT3& origin, const XMFLOAT3& direction, float maxDistance, uint32_t layerMask,
                 EntityID ignoreEntity, RaycastHit& outHit)
    {
        outHit = {};
        s_LastRaycastHit = {};
        const XMVECTOR rayOrigin = XMLoadFloat3(&origin);
        const XMVECTOR rawDirection = XMLoadFloat3(&direction);
        if (XMVectorGetX(XMVector3LengthSq(rawDirection)) < 1.0e-12f || maxDistance <= 0.0f)
        {
            return false;
        }
        const XMVECTOR rayDirection = XMVector3Normalize(rawDirection);

        bool found = false;
        for (EntityID entity : ComponentManager::GetDenseEntities<PhysicsComponent>())
        {
            if (!IsQueryTarget(entity, layerMask, ignoreEntity))
            {
                continue;
            }
            const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            const ColliderShape shape = BuildColliderShape(entity, physics, transform);

            RaycastHit candidate;
            if (!IntersectRayCollider(shape, rayOrigin, rayDirection, candidate) || candidate.Distance > maxDistance)
            {
                continue;
            }
            if (!found || candidate.Distance < outHit.Distance)
            {
                candidate.HitEntity = entity;
                outHit = candidate;
                found = true;
            }
        }
        s_LastRaycastHit = outHit;
        return found;
    }

    const RaycastHit& GetLastRaycastHit()
    {
        return s_LastRaycastHit;
    }

    EntityID OverlapSphereNearest(const XMFLOAT3& center, float radius, uint32_t layerMask, EntityID ignoreEntity)
    {
        const XMVECTOR point = XMLoadFloat3(&center);
        EntityID nearest = g_kINVALID_ENTITY;
        float nearestDistance = FLT_MAX;
        for (EntityID entity : ComponentManager::GetDenseEntities<PhysicsComponent>())
        {
            if (!IsQueryTarget(entity, layerMask, ignoreEntity))
            {
                continue;
            }
            const auto& physics = ComponentManager::GetComponentUnchecked<PhysicsComponent>(entity);
            const auto& transform = ComponentManager::GetComponentUnchecked<TransformComponent>(entity);
            const float distance = DistanceToCollider(BuildColliderShape(entity, physics, transform), point);
            if (distance <= radius && distance < nearestDistance)
            {
                nearest = entity;
                nearestDistance = distance;
            }
        }
        return nearest;
    }

    XMFLOAT3 GetGravity()
    {
        if (PhysicsSystem* physicsSystem = SystemManager::GetSystem<PhysicsSystem>())
        {
            return physicsSystem->GetSettings().Gravity;
        }
        return {0.0f, -9.81f, 0.0f};
    }

    void SetGravity(const XMFLOAT3& gravity)
    {
        PhysicsSystem* physicsSystem = SystemManager::GetSystem<PhysicsSystem>();
        if (!physicsSystem)
        {
            return;
        }
        if (!s_GravityBeforeScript)
        {
            s_GravityBeforeScript = physicsSystem->GetSettings().Gravity;
        }
        physicsSystem->SetGravity(gravity);
    }

    // ============================================================================
    // Audio
    // ============================================================================
    bool PlayOneShot(const std::string& path, float volume)
    {
        LiveMusic::XAudioMusicPlayer* player = AcquireOneShotPlayer();
        if (!player || !player->OpenWav(ResolveAudioPath(path)))
        {
            return false;
        }
        player->SetVolume(volume);
        return player->Play();
    }

    bool PlayMusic(const std::string& path, bool loop)
    {
        AudioState& audio = Audio();
        if (!audio.Music)
        {
            audio.Music = std::make_unique<LiveMusic::XAudioMusicPlayer>();
        }
        audio.MusicLoop = loop;
        if (!audio.Music->OpenWav(ResolveAudioPath(path)))
        {
            return false;
        }
        return audio.Music->Play();
    }

    void StopMusic()
    {
        AudioState& audio = Audio();
        audio.MusicLoop = false;
        if (audio.Music)
        {
            audio.Music->Stop();
        }
    }

    void SetMusicVolume(float volume)
    {
        AudioState& audio = Audio();
        if (!audio.Music)
        {
            audio.Music = std::make_unique<LiveMusic::XAudioMusicPlayer>();
        }
        audio.Music->SetVolume(volume);
    }

    void StopAllAudio()
    {
        // プレイヤーごと破棄して XAudio2 エンジンも解放する（再生停止後に音が残らない）
        AudioState& audio = Audio();
        audio.OneShots.clear();
        audio.Music.reset();
        audio.MusicLoop = false;
    }
}
