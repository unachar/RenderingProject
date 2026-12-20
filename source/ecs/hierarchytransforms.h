#pragma once
#include "entityhierarchy.h"
#include "transformmath.h"
#include <array>
#include <cstddef>
#include <cstring>
#include <span>
#include <type_traits>

namespace EntityHierarchy
{
    namespace Detail
    {
        struct TransformUpdateScratch
        {
            static constexpr Entity kFastEntityLimit = 131072u;
            std::vector<uint32_t> CompletedStamp;
            std::vector<uint32_t> RefreshedStamp;
            std::vector<uint32_t> VisitingStamp;
            std::vector<Entity> Chain;
            std::unordered_set<Entity> OverflowCompleted;
            std::unordered_set<Entity> OverflowRefreshed;
            std::unordered_set<Entity> OverflowVisiting;
            uint32_t PassGeneration = 0;
            uint32_t VisitGeneration = 0;

            void BeginPass()
            {
                ++PassGeneration;
                if (PassGeneration == 0)
                {
                    std::fill(CompletedStamp.begin(), CompletedStamp.end(), 0u);
                    std::fill(RefreshedStamp.begin(), RefreshedStamp.end(), 0u);
                    PassGeneration = 1;
                }
                OverflowCompleted.clear();
                OverflowRefreshed.clear();
            }

            void BeginVisit()
            {
                ++VisitGeneration;
                if (VisitGeneration == 0)
                {
                    std::fill(VisitingStamp.begin(), VisitingStamp.end(), 0u);
                    VisitGeneration = 1;
                }
                OverflowVisiting.clear();
            }

            void EnsureCapacity(Entity entity)
            {
                if (entity < kFastEntityLimit && entity >= CompletedStamp.size())
                {
                    const size_t nextSize = (std::min)(static_cast<size_t>(kFastEntityLimit),
                                                       (std::max)(static_cast<size_t>(entity) + 1,
                                                                  CompletedStamp.size() * 2 + 256));
                    CompletedStamp.resize(nextSize, 0u);
                    RefreshedStamp.resize(nextSize, 0u);
                    VisitingStamp.resize(nextSize, 0u);
                }
            }

            bool IsCompleted(Entity entity) const
            {
                if (entity < CompletedStamp.size())
                {
                    return CompletedStamp[entity] == PassGeneration;
                }
                return OverflowCompleted.count(entity) != 0;
            }

            void MarkCompleted(Entity entity)
            {
                EnsureCapacity(entity);
                if (entity < CompletedStamp.size())
                {
                    CompletedStamp[entity] = PassGeneration;
                }
                else
                {
                    OverflowCompleted.insert(entity);
                }
            }

            bool IsRefreshed(Entity entity) const
            {
                if (entity < RefreshedStamp.size())
                {
                    return RefreshedStamp[entity] == PassGeneration;
                }
                return OverflowRefreshed.count(entity) != 0;
            }

            void MarkRefreshed(Entity entity)
            {
                EnsureCapacity(entity);
                if (entity < RefreshedStamp.size())
                {
                    RefreshedStamp[entity] = PassGeneration;
                }
                else
                {
                    OverflowRefreshed.insert(entity);
                }
            }

            bool MarkVisiting(Entity entity)
            {
                EnsureCapacity(entity);
                if (entity < VisitingStamp.size())
                {
                    if (VisitingStamp[entity] == VisitGeneration)
                    {
                        return false;
                    }
                    VisitingStamp[entity] = VisitGeneration;
                    return true;
                }
                return OverflowVisiting.insert(entity).second;
            }
        };

        inline TransformUpdateScratch& GetTransformUpdateScratch()
        {
            static TransformUpdateScratch scratch;
            return scratch;
        }
    }

    // Resolve parents before children regardless of component storage order.
    // parent(id) validates transformAt(id).Parent; notify must not mutate the hierarchy.
    // Runtime can supply a dense lookup aligned with entities and validate the already-read parent ID.
    template <typename TransformLookup, typename ParentLookup, typename Notify, typename DenseLookup = std::nullptr_t,
              typename ValidateParent = std::nullptr_t>
    void UpdateTransforms(const std::vector<Entity>& entities, TransformLookup transformAt, ParentLookup parent,
                          Notify notify, DenseLookup denseAt = nullptr, ValidateParent validateParent = nullptr)
    {
        using namespace DirectX;
        if (entities.empty())
        {
            return;
        }
        auto& scratch = Detail::GetTransformUpdateScratch();
        scratch.BeginPass();
        const auto refreshWorld = [&](Entity entity, auto& transform) {
            if (transform.IsDirty)
            {
                if constexpr (requires { transform.HasAffineWorld; })
                {
                    if (transform.HasAffineWorld &&
                        (!TransformMath::Same(transform.Position, transform.AffinePosition) ||
                         !TransformMath::Same(transform.Rotation, transform.AffineRotation) ||
                         !TransformMath::Same(transform.Scale, transform.AffineScale)))
                    {
                        transform.HasAffineWorld = false;
                    }
                }
                XMStoreFloat4x4(&transform.WorldMatrix, TransformMath::World(transform));
                transform.IsDirty = false;
                scratch.MarkRefreshed(entity);
                notify(entity);
            }
        };
        // Keep sparse hierarchies on the validated child list without allocating.
        constexpr bool useDenseLookup = !std::is_same_v<DenseLookup, std::nullptr_t>;
        std::array<Entity, useDenseLookup ? 128 : 0> children;
        size_t childCount = 0;
        bool hasChild = false;
        for (size_t index = 0; index < entities.size(); ++index)
        {
            const Entity entity = entities[index];
            auto& transform = [&]() -> decltype(auto) {
                if constexpr (useDenseLookup)
                {
                    return denseAt(index);
                }
                else
                {
                    return transformAt(entity);
                }
            }();
            // A missing link needs no registry query. Still clear stale parent frames after a restore.
            if (transform.Parent != None || transform.HasParentWorld)
            {
                const bool validParent = [&]() {
                    if constexpr (useDenseLookup)
                    {
                        return validateParent(transform.Parent);
                    }
                    else
                    {
                        return parent(entity) != None;
                    }
                }();
                if (validParent)
                {
                    hasChild = true;
                    if constexpr (useDenseLookup)
                    {
                        if (childCount < children.size())
                        {
                            children[childCount] = entity;
                            ++childCount;
                        }
                    }
                    continue;
                }
                transform.Parent = None;
                transform.HasParentWorld = false;
            }
            refreshWorld(entity, transform);
            if constexpr (useDenseLookup)
            {
                // Established storage needs only the stamp write; grow or use overflow on the original slow path.
                if (entity < scratch.CompletedStamp.size())
                {
                    scratch.CompletedStamp[entity] = scratch.PassGeneration;
                    continue;
                }
            }
            scratch.MarkCompleted(entity);
        }
        if (!hasChild)
        {
            return;
        }
        const auto resolveChild = [&](Entity entity, auto& transform, Entity parentEntity) {
            if (parentEntity != None)
            {
                const auto& parentTransform = transformAt(parentEntity);
                XMFLOAT4X4 parentWorld;
                bool canReuseParentMatrix = scratch.IsRefreshed(parentEntity);
                if constexpr (requires { parentTransform.HasPreviousWorld; })
                {
                    if (parentTransform.HasPreviousWorld && !parentTransform.IsDirty)
                    {
                        canReuseParentMatrix = true;
                    }
                }
                if (canReuseParentMatrix)
                {
                    parentWorld = parentTransform.WorldMatrix;
                }
                else
                {
                    XMStoreFloat4x4(&parentWorld, TransformMath::World(parentTransform));
                }
                if (!transform.HasParentWorld)
                {
                    transform.ParentWorldMatrix = parentWorld;
                    transform.HasParentWorld = true;
                }
                else if (std::memcmp(&parentWorld, &transform.ParentWorldMatrix, sizeof(parentWorld)) != 0)
                {
                    const XMMATRIX previous = XMLoadFloat4x4(&transform.ParentWorldMatrix);
                    TransformMath::InheritParent(transform, previous, XMLoadFloat4x4(&parentWorld));
                    transform.ParentWorldMatrix = parentWorld;
                }
            }
            else
            {
                transform.Parent = None;
                transform.HasParentWorld = false;
            }
            refreshWorld(entity, transform);
            scratch.MarkCompleted(entity);
        };
        std::span<const Entity> worklist = entities;
        if constexpr (useDenseLookup)
        {
            // If the bounded list filled, scan the original dense order.
            if (childCount < children.size())
            {
                worklist = std::span(children).first(childCount);
            }
        }
        const auto nextParent = [&](Entity child) {
            if constexpr (useDenseLookup)
            {
                const Entity candidate = transformAt(child).Parent;
                return validateParent(candidate) ? candidate : None;
            }
            else
            {
                return parent(child);
            }
        };
        for (Entity entity : worklist)
        {
            if (scratch.IsCompleted(entity))
            {
                continue;
            }
            // Pass 1 validated this link. A completed parent needs no chain walk or cycle detection.
            auto& transform = transformAt(entity);
            const Entity parentEntity = transform.Parent;
            if (parentEntity != None && scratch.IsCompleted(parentEntity))
            {
                resolveChild(entity, transform, parentEntity);
                continue;
            }
            scratch.Chain.clear();
            scratch.BeginVisit();
            Entity current = entity;
            Entity cut = None;
            for (; current != None && !scratch.IsCompleted(current); current = nextParent(current))
            {
                if (!scratch.MarkVisiting(current))
                {
                    cut = current;
                    auto& cyclic = transformAt(current);
                    cyclic.Parent = None;
                    cyclic.HasParentWorld = false;
                    break;
                }
                scratch.Chain.push_back(current);
            }
            // The next entry (or the walk endpoint) is the parent validated on descent.
            // The only link changed during resolution is the broken edge at the repeated node.
            for (auto it = scratch.Chain.rbegin(); it != scratch.Chain.rend(); ++it)
            {
                resolveChild(*it, transformAt(*it), *it == cut ? None : current);
                current = *it;
            }
        }
    }
}
