#include "pch.h"
#include "proceduralinstances.h"
#include "graphicsdevice.h"
#include <algorithm>
#include <cmath>
#include <numeric>

namespace
{
    struct Retired
    {
        UINT64 Fence = 0;
        ComPtr<ID3D12Resource> Resource;
    };
    std::vector<ProceduralInstances::SetPtr> g_Sets;
    std::vector<Retired> g_Retired;
}

UINT64 ProceduralInstanceSet::GpuBytes() const
{
    UINT64 bytes = 0;
    for (const auto& resource : {VertexBuffer, Input, Output})
    {
        if (resource)
        {
            bytes += resource->GetDesc().Width;
        }
    }
    return bytes;
}

void ProceduralInstanceSet::UpdateSetBounds()
{
    // 1 つの形を囲む球を各インスタンスへ運び、その中心と届く距離から全体の球を作る
    const XMVECTOR local = XMVectorSetW(XMLoadFloat3(&BoundsCenter), 1.0f);
    const float localRadius = XMVectorGetX(XMVector3Length(XMLoadFloat3(&BoundsExtents)));
    XMVECTOR low = XMVectorReplicate(FLT_MAX), high = XMVectorReplicate(-FLT_MAX);
    uint64_t hash = 1469598103934665603ull ^ GeometryHash;
    const auto reach = [&](const XMFLOAT4X4& m, XMVECTOR& center) {
        const XMMATRIX matrix = XMLoadFloat4x4(&m);
        center = XMVector3Transform(local, matrix);
        const XMVECTOR scale = XMVectorMax(XMVector3LengthSq(matrix.r[0]), XMVectorMax(XMVector3LengthSq(matrix.r[1]), XMVector3LengthSq(matrix.r[2])));
        return localRadius * std::sqrt(XMVectorGetX(scale));
    };
    for (const auto& m : Transforms)
    {
        XMVECTOR center;
        const XMVECTOR r = XMVectorReplicate(reach(m, center));
        low = XMVectorMin(low, XMVectorSubtract(center, r)), high = XMVectorMax(high, XMVectorAdd(center, r));
        uint64_t words[8];
        memcpy(words, &m, sizeof(words));
        for (const uint64_t word : words)
        {
            hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
            hash ^= hash >> 32;
        }
    }
    ContentHash = hash;
    if (!Transforms.empty())
    {
        XMStoreFloat3(&SetCenter, XMVectorScale(XMVectorAdd(low, high), 0.5f));
        SetRadius = XMVectorGetX(XMVector3Length(XMVectorSubtract(high, low))) * 0.5f;
    }
}

bool ProceduralInstanceSet::GetWorldSphere(XMFLOAT3& center, float& radius) const
{
    if (SetRadius <= 0.0f || !Registry::IsAlive(Carrier) || !ComponentManager::HasComponent<TransformComponent>(Carrier))
    {
        return false;
    }
    const XMMATRIX world = XMLoadFloat4x4(&ComponentManager::GetComponentUnchecked<TransformComponent>(Carrier).WorldMatrix);
    XMStoreFloat3(&center, XMVector3Transform(XMVectorSetW(XMLoadFloat3(&SetCenter), 1.0f), world));
    const XMVECTOR scale = XMVectorMax(XMVector3LengthSq(world.r[0]), XMVectorMax(XMVector3LengthSq(world.r[1]), XMVector3LengthSq(world.r[2])));
    radius = SetRadius * std::sqrt(XMVectorGetX(scale));
    return true;
}

uint64_t ProceduralInstanceSet::ShadowKey(bool moving) const
{
    uint64_t hash = ContentHash ^ (moving ? 1u : 0u);
    uint64_t words[8];
    memcpy(words, &ComponentManager::GetComponentUnchecked<TransformComponent>(Carrier).WorldMatrix, sizeof(words));
    for (const uint64_t word : words)
    {
        hash = (hash ^ word) * 0x9e3779b97f4a7c15ull;
        hash ^= hash >> 32;
    }
    return hash;
}

const std::vector<ProceduralInstances::SetPtr>& ProceduralInstances::Sets()
{
    return g_Sets;
}

void ProceduralInstances::Add(SetPtr set)
{
    g_Sets.push_back(std::move(set));
}

void ProceduralInstances::Retain(ComPtr<ID3D12Resource> resource)
{
    if (resource)
    {
        g_Retired.push_back({GraphicsDevice::GetPendingSubmissionFence(), std::move(resource)});
    }
}

void ProceduralInstances::Remove(const SetPtr& set)
{
    if (!set || std::erase(g_Sets, set) == 0)
    {
        return;
    }
    Retain(set->VertexBuffer);
    Retain(set->Input);
    Retain(set->Output);
}

void ProceduralInstances::Collect()
{
    if (g_Retired.empty())
    {
        return;
    }
    const UINT64 completed = GraphicsDevice::GetCompletedFence();
    std::erase_if(g_Retired, [completed](const Retired& entry) { return entry.Fence <= completed; });
}

void ProceduralInstances::Shutdown()
{
    g_Sets.clear();
    g_Retired.clear();
}

const std::vector<uint32_t>& ProceduralInstances::SelectForRays(ProceduralInstanceSet& set, const XMFLOAT3& camera, size_t budget)
{
    const size_t count = set.Transforms.size();
    budget = (std::min)(budget, count);
    // 全部入るなら選ばない。入らないときも、カメラが 2 m 以上動くまでは同じ組を使う（TLAS と GI の履歴を揺らさない）
    const float dx = camera.x - set.RayCenter.x, dy = camera.y - set.RayCenter.y, dz = camera.z - set.RayCenter.z;
    if (set.RayBudget == budget && set.RayInstances.size() == budget && (budget == count || dx * dx + dy * dy + dz * dz < 4.0f))
    {
        return set.RayInstances;
    }
    set.RayBudget = budget, set.RayCenter = camera;
    set.RayInstances.resize(count);
    std::iota(set.RayInstances.begin(), set.RayInstances.end(), 0u);
    if (budget < count)
    {
        const XMMATRIX world =
            XMLoadFloat4x4(&ComponentManager::GetComponentUnchecked<TransformComponent>(set.Carrier).WorldMatrix);
        const XMVECTOR eye = XMLoadFloat3(&camera);
        std::vector<float> distance(count);
        for (size_t i = 0; i < count; ++i)
        {
            const auto& m = set.Transforms[i];
            const XMVECTOR p = XMVector3Transform(XMVectorSet(m._41, m._42, m._43, 1), world);
            distance[i] = XMVectorGetX(XMVector3LengthSq(XMVectorSubtract(p, eye)));
        }
        std::nth_element(set.RayInstances.begin(), set.RayInstances.begin() + static_cast<std::ptrdiff_t>(budget), set.RayInstances.end(),
                         [&](uint32_t a, uint32_t b) { return distance[a] < distance[b]; });
        set.RayInstances.resize(budget);
        std::sort(set.RayInstances.begin(), set.RayInstances.end());
    }
    return set.RayInstances;
}
