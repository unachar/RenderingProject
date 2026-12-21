#include "GpuSceneCommon.hlsli"
#include "VirtualGeometryCommon.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t0);
StructuredBuffer<uint4> Objects : register(t1);
StructuredBuffer<VirtualGeometryGPUAsset> Assets : register(t2);
StructuredBuffer<VirtualGeometryGPUCluster> Clusters : register(t3);
StructuredBuffer<VirtualGeometryGPUGroup> Groups : register(t4);
StructuredBuffer<uint> Hierarchy : register(t5);
StructuredBuffer<uint> Roots : register(t6);
ByteAddressBuffer ObjectCount : register(t7);
ByteAddressBuffer Materials : register(t8);
Texture2D<float> HiZ : register(t9);
StructuredBuffer<uint4> Residency : register(t10);
globallycoherent RWStructuredBuffer<uint> GroupStates : register(u0);
RWStructuredBuffer<VisibleVirtualCluster> Visible : register(u1);
RWByteAddressBuffer Statistics : register(u2);
RWByteAddressBuffer Arguments : register(u3);
RWStructuredBuffer<uint> Success : register(u4);
RWStructuredBuffer<uint> TraversalQueue : register(u5);
RWByteAddressBuffer PageRequestBits : register(u6);
RWByteAddressBuffer PageRequests : register(u7);
RWByteAddressBuffer PageUsage : register(u8);
RWStructuredBuffer<uint> LodHistory : register(u9);
// 世代の下位・上位、アセット、グループの先頭、グループ数、エポック、パディング。
StructuredBuffer<uint4> HistoryHeaders : register(t11);
RWStructuredBuffer<VisibleVirtualCluster> FirstVisible : register(u10);
RWStructuredBuffer<VisibleVirtualCluster> Deferred : register(u11);
RWStructuredBuffer<VisibleVirtualCluster> SecondVisible : register(u12);
RWStructuredBuffer<VisibleVirtualCluster> CombinedVisible : register(u13);
RWByteAddressBuffer TemporalCounters : register(u14);
RWByteAddressBuffer TemporalArguments : register(u15);

cbuffer Parameters : register(b0)
{
    row_major float4x4 VP;
    row_major float4x4 PreviousVP;
    float4 Camera;
    uint Capacity, ObjectCapacity, AssetCount, MaterialCount;
    uint EnableFrustum, EnableCone, EnableOcclusion, Enabled;
    float Bias;
    float2 HiZSize;
    uint HiZMips;
    float ProjectionPixels, TargetPixels;
    int ForceLevel;
    uint StateCapacity;
    uint PageCount, PageRequestCapacity;
    uint2 StreamingPadding;
    uint HistorySlots, HistoryCapacity, ResetHistory, TwoPass;
    float HysteresisFraction;
    uint HysteresisEnabled, TemporalPhase, OrthographicProjection;
};

groupshared uint StateBase, QueueBase, QueueCount, QueueCursor, OutputBase, OutputCount, Accepted;
groupshared uint CurrentClusters[64];

void Stat(uint offset, uint value = 1)
{
    uint unused;
    Statistics.InterlockedAdd(offset, value, unused);
}

void StatWaveSum(uint offset, uint value)
{
    const uint waveTotal = WaveActiveSum(value);
    if (WaveIsFirstLane() && waveTotal != 0u)
    {
        Stat(offset, waveTotal);
    }
}

struct VGInstanceCullCache
{
    float MaxScale;
    float DisplacementScale;
    bool ConeCullAllowed;
    bool OcclusionAllowed;
};

VGInstanceCullCache BuildVGInstanceCullCache(GPUInstanceData instance)
{
    VGInstanceCullCache cache;
    cache.DisplacementScale = 0.0f;
    if (instance.MaterialIndex < MaterialCount)
    {
        cache.DisplacementScale = LoadSceneDisplacement(Materials, instance.MaterialIndex).y;
    }

    float3 a = instance.World[0].xyz;
    float3 b = instance.World[1].xyz;
    float3 c = instance.World[2].xyz;
    const float dotAA = dot(a, a);
    const float dotBB = dot(b, b);
    const float dotCC = dot(c, c);
    const float ab = abs(dot(a, b));
    const float ac = abs(dot(a, c));
    const float bc = abs(dot(b, c));
    // グラム行列の最大固有値に対する Gershgorin の上限。
    cache.MaxScale = sqrt(max(dotAA + ab + ac, max(dotBB + ab + bc, dotCC + ac + bc)));

    cache.ConeCullAllowed = false;
    if (EnableCone != 0u && cache.DisplacementScale == 0.0f)
    {
        const float3 sizes = sqrt(float3(dotAA, dotBB, dotCC));
        const float minSize = min(sizes.x, min(sizes.y, sizes.z));
        const float maxSize = max(sizes.x, max(sizes.y, sizes.z));
        if (minSize >= 1e-6f && dot(cross(a, b), c) > 0.0f && (maxSize - minSize) <= sizes.x * 1e-4f)
        {
            const float invXY = rcp(sizes.x * sizes.y);
            const float invXZ = rcp(sizes.x * sizes.z);
            const float invYZ = rcp(sizes.y * sizes.z);
            if (ab * invXY + ac * invXZ + bc * invYZ <= 1e-4f)
            {
                cache.ConeCullAllowed = true;
            }
        }
    }

    cache.OcclusionAllowed = false;
    if (EnableOcclusion != 0u)
    {
        if (TemporalPhase == 2u)
        {
            cache.OcclusionAllowed = true;
        }
        else
        {
            cache.OcclusionAllowed =
                all(instance.World[0] == instance.PreviousWorld[0]) &&
                all(instance.World[1] == instance.PreviousWorld[1]) &&
                all(instance.World[2] == instance.PreviousWorld[2]) &&
                all(instance.World[3] == instance.PreviousWorld[3]);
        }
    }
    return cache;
}

float4 WorldSphereCached(float4 bounds, GPUInstanceData instance, VGInstanceCullCache cache)
{
    float3 localCenter = bounds.xyz;
    float localRadius = bounds.w;
    if (cache.DisplacementScale != 0.0f)
    {
        if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
        {
            // 六角ストキャスティック変位 [-0.85, +1.85] * scale の中心 (+0.5 * scale) と半径 (1.35 * |scale|) を反映する。
            localCenter.y += 0.5f * cache.DisplacementScale;
            localRadius += 1.35f * abs(cache.DisplacementScale);
        }
        else
        {
            localRadius += 1.15f * abs(cache.DisplacementScale);
        }
    }
    return float4(mul(float4(localCenter, 1.0f), instance.World).xyz, localRadius * cache.MaxScale);
}

bool FrustumCull(float4 sphere)
{
    const float frustumGuard = 1.02f;
    float4 c0 = float4(VP[0][0], VP[1][0], VP[2][0], VP[3][0]);
    float4 c1 = float4(VP[0][1], VP[1][1], VP[2][1], VP[3][1]);
    float4 c2 = float4(VP[0][2], VP[1][2], VP[2][2], VP[3][2]);
    float4 c3 = float4(VP[0][3], VP[1][3], VP[2][3], VP[3][3]);
    float4 guardedC3 = c3 * frustumGuard;
    float4 planes[6] = {guardedC3 + c0, guardedC3 - c0, guardedC3 + c1, guardedC3 - c1, c2, c3 - c2};
    [unroll] for (uint plane = 0; plane < 6; ++plane)
    {
        if (dot(float4(sphere.xyz, 1.0f), planes[plane]) < -sphere.w * length(planes[plane].xyz))
        {
            return true;
        }
    }
    return false;
}

bool VGHiZOccludes(float depth, float nearest, float bias)
{
    // Preserve the original min(1, depth) and subtraction order at a reverse-Z boundary.
    return isfinite(depth) && nearest < min(1.0f, depth) - bias;
}

bool OcclusionCullCached(float4 sphere, VGInstanceCullCache cache)
{
    if (!cache.OcclusionAllowed)
    {
        return false;
    }
    const row_major float4x4 projectionMatrix = TemporalPhase == 2 ? VP : PreviousVP;
    const float4 clipCenter = mul(float4(sphere.xyz, 1.0f), projectionMatrix);
    const float4 clipAxisX = projectionMatrix[0] * sphere.w;
    const float4 clipAxisY = projectionMatrix[1] * sphere.w;
    const float4 clipAxisZ = projectionMatrix[2] * sphere.w;
    const float4 baseNeg = clipCenter - clipAxisX;
    const float4 basePos = clipCenter + clipAxisX;
    const float4 yNeg0 = baseNeg - clipAxisY;
    const float4 yPos0 = baseNeg + clipAxisY;
    const float4 yNeg1 = basePos - clipAxisY;
    const float4 yPos1 = basePos + clipAxisY;
    const float4 corners[8] = {
        yNeg0 - clipAxisZ, yNeg1 - clipAxisZ, yPos0 - clipAxisZ, yPos1 - clipAxisZ,
        yNeg0 + clipAxisZ, yNeg1 + clipAxisZ, yPos0 + clipAxisZ, yPos1 + clipAxisZ
    };

    float2 minimum = 1.0f;
    float2 maximum = 0.0f;
    float nearest = 0.0f;
    [unroll] for (uint corner = 0; corner < 8; ++corner)
    {
        const float4 clip = corners[corner];
        if (!all(isfinite(clip)) || clip.w <= 1e-5f || clip.z <= 0.0f || clip.z >= clip.w)
        {
            return false;
        }
        const float3 ndc = clip.xyz / clip.w;
        const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        minimum = min(minimum, uv);
        maximum = max(maximum, uv);
        nearest = max(nearest, ndc.z);
    }
    const float2 invHiZSize = rcp(HiZSize);
    minimum -= invHiZSize;
    maximum += invHiZSize;
    if (any(minimum < 0.0f) || any(maximum >= 1.0f) || any(maximum < minimum))
    {
        return false;
    }
    // 投影矩形サイズから開始 mip を O(1) で推定し、GetDimensions の反復呼び出しを最小限に抑える。
    const float2 rectPixels = (maximum - minimum) * HiZSize;
    const float maxExtent = max(rectPixels.x, rectPixels.y);
    uint startMip = maxExtent > 1.0f ? min((uint)ceil(log2(maxExtent)), max(HiZMips, 1u) - 1u) : 0u;
    if (startMip > 0u)
    {
        --startMip;
    }
    for (uint mip = startMip; mip < HiZMips; ++mip)
    {
        uint width, height, mips;
        HiZ.GetDimensions(mip, width, height, mips);
        uint2 first = min((uint2)floor(minimum * float2(width, height)), uint2(width - 1u, height - 1u));
        uint2 last = min((uint2)floor(maximum * float2(width, height)), uint2(width - 1u, height - 1u));
        if (any(last - first > 1u))
        {
            continue;
        }
        // The footprint now contains at most four distinct texels. If one is open
        // or invalid, later texels cannot make the cluster occluded.
        const float bias = max(Bias, 0.0f);
        if (!VGHiZOccludes(HiZ.Load(int3(first, mip)), nearest, bias))
        {
            return false;
        }
        if (first.x != last.x &&
            !VGHiZOccludes(HiZ.Load(int3(last.x, first.y, mip)), nearest, bias))
        {
            return false;
        }
        if (first.y != last.y)
        {
            if (!VGHiZOccludes(HiZ.Load(int3(first.x, last.y, mip)), nearest, bias))
            {
                return false;
            }
            if (first.x != last.x &&
                !VGHiZOccludes(HiZ.Load(int3(last, mip)), nearest, bias))
            {
                return false;
            }
        }
        return true;
    }
    return false;
}

bool ConeCullCached(VirtualGeometryGPUCluster cluster, GPUInstanceData instance, VGInstanceCullCache cache)
{
    if (!cache.ConeCullAllowed || cluster.Cone.w >= 1.0f)
    {
        return false;
    }
    if (OrthographicProjection != 0u)
    {
        // 正射影の符号付き面積はローカル法線とクリップ X・Y 列の外積との内積に比例する。
        // MeshNodeBackFacing と同じ向きで、視点の移動・ジッター・深度の向きには依存しない。
        const float3x3 clip = mul((float3x3)instance.World, (float3x3)VP);
        const float3 ray = cross(clip._m00_m10_m20, clip._m01_m11_m21);
        const float scale = length(ray);
        // 無効な投影・ほぼ潰れた軸では棄却しない。境界では法線コーンの丸め誤差に余裕を持たせる。
        return VP[3].w == 1.0f && scale > 1e-15f && asuint(scale) < 0x7f800000u &&
               dot(cluster.Cone.xyz, ray) > (cluster.Cone.w + 1e-3f) * scale;
    }
    float3 apex = mul(float4(cluster.ConeApex.xyz, 1.0f), instance.World).xyz;
    float3 axis = normalize(mul(cluster.Cone.xyz, (float3x3)instance.World));
    float3 delta = apex - Camera.xyz;
    float distance = length(delta);
    if (distance <= 1e-5f)
    {
        return false;
    }
    return dot(axis, delta) >= (cluster.Cone.w + 1e-5f) * distance;
}

bool Reserve(uint counter, uint amount, uint limit, out uint base)
{
    uint first = Statistics.Load(counter), observed;
    [allow_uav_condition] while (true)
    {
        if (amount > limit || first > limit - amount)
        {
            base = 0;
            return false;
        }
        Statistics.InterlockedCompareExchange(counter, first, first + amount, observed);
        if (first == observed)
        {
            base = first;
            return true;
        }
        first = observed;
    }
}

[numthreads(64, 1, 1)] void Reset(uint3 id : SV_DispatchThreadID) {
    if (id.x < 64)
    {
        Statistics.Store(id.x * 4, 0);
    }
    if (id.x < 192)
    {
        TemporalCounters.Store(id.x * 4, 0);
    }
    if (ResetHistory != 0 && id.x < HistoryCapacity)
    {
        LodHistory[id.x] = 0;
    }
    if (id.x < ObjectCapacity)
    {
        Success[id.x] = 0;
    }
    if (id.x == 0)
    {
        PageRequests.Store4(0, uint4(0, 0, 0, 0));
    }
    if (id.x < (PageCount + 31) / 32)
    {
        PageRequestBits.Store(id.x * 4, 0);
        PageUsage.Store(id.x * 4, 0);
    }
}[numthreads(1, 1, 1)] void BuildArguments()
{
    uint count = Statistics.Load(4);
    uint x = min(count, 65535u);
    Arguments.Store3(0, uint3(x, count ? (count + x - 1) / x : 1, 1));
}

bool PageResident(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster)
{
    uint page = asset.VertexOffset + cluster.PageIndex;
    bool resident = cluster.PageIndex < asset.TriangleOffset && page < PageCount && Residency[page].z != 0;
    if (resident)
    {
        // 中間ページはクラスターが置換されてもカットの依存先であり続ける。
        // 使用状況を更新し、退去と詳細化のループを避ける。
        uint unused;
        PageUsage.InterlockedOr((page / 32) * 4, 1u << (page & 31u), unused);
    }
    return resident;
}

void RequestPage(VirtualGeometryGPUAsset asset, VirtualGeometryGPUCluster cluster, bool predicted = false)
{
    uint page = asset.VertexOffset + cluster.PageIndex;
    if (cluster.PageIndex >= asset.TriangleOffset || page >= PageCount)
    {
        return;
    }
    uint previous;
    uint mask = 1u << (page & 31u);
    if (predicted)
    {
        if (Residency[page].z != 0)
        {
            return;
        }
        uint forecast;
        PageRequests.InterlockedAdd(8, 1, forecast);
        if (forecast >= min(128u, PageRequestCapacity / 8))
        {
            return;
        }
    }
    else
    {
        // 後から来た実際の要求が、このビットを通じて先行する予測追加を昇格させる。
        PageUsage.InterlockedOr((page / 32) * 4, mask, previous);
    }
    PageRequestBits.InterlockedOr((page / 32) * 4, mask, previous);
    if ((previous & mask) != 0)
    {
        return;
    }
    uint offset;
    PageRequests.InterlockedAdd(0, 1, offset);
    if (offset < PageRequestCapacity)
    {
        PageRequests.Store(16 + offset * 4, page | (predicted ? 0x80000000u : 0u));
    }
    else
    {
        PageRequests.InterlockedAdd(4, 1, previous);
    }
}

void ResidentCut(VirtualGeometryGPUAsset asset, GPUInstanceData instance, VGInstanceCullCache cullCache, uint4 selected,
                 uint assetId, uint object, uint lane)
{
    for (uint index = lane; index < asset.ClusterCount; index += 64)
    {
        TraversalQueue[QueueBase + index] = 0;
    }
    AllMemoryBarrierWithGroupSync();
    for (uint root = lane; root < asset.RootCount; root += 64)
    {
        uint index = Roots[asset.RootOffset + root];
        if (!PageResident(asset, Clusters[asset.ClusterOffset + index]))
        {
            InterlockedAnd(Accepted, 0);
        }
        TraversalQueue[QueueBase + index] = 1;
    }
    AllMemoryBarrierWithGroupSync();
    if (Accepted == 0)
    {
        if (lane == 0)
        {
            Stat(12);
        }
        return;
    }
    int height = int((asset.Flags >> 8) & 63u);
    for (int level = height - 1; level >= 0; --level)
    {
        for (uint index = lane; index < asset.GroupCount; index += 64)
        {
            VirtualGeometryGPUGroup node = Groups[asset.GroupOffset + index];
            if (node.Level != uint(level) || (GroupStates[StateBase + index] & 1u) == 0)
            {
                continue;
            }
            bool active = true;
            for (uint parent = 0; parent < node.ParentCount; ++parent)
            {
                uint cluster = Hierarchy[asset.HierarchyIndexOffset + node.FirstParent + parent];
                active = active && TraversalQueue[QueueBase + cluster] == 1;
            }
            if (!active)
            {
                continue;
            }
            float4 sphere = WorldSphereCached(node.Bounds, instance, cullCache);
            if ((EnableFrustum != 0 && FrustumCull(sphere)) || OcclusionCullCached(sphere, cullCache))
            {
                continue;
            }
            bool resident = true;
            // このディスパッチ中に常駐状態は変わらず、使用・要求ビットは立つだけ。
            // 同じページが連続すれば最初の実要求で予測分の昇格まで済む。
            uint previousPage = 0u;
            for (uint child = 0; child < node.ChildCount; ++child)
            {
                uint indexInAsset = Hierarchy[asset.HierarchyIndexOffset + node.FirstChild + child];
                VirtualGeometryGPUCluster cluster = Clusters[asset.ClusterOffset + indexInAsset];
                if (child != 0u && previousPage == cluster.PageIndex)
                {
                    continue;
                }
                previousPage = cluster.PageIndex;
                if (!PageResident(asset, cluster))
                {
                    resident = false;
                    RequestPage(asset, cluster);
                }
            }
            if (!resident)
            {
                continue;
            }
            for (uint parent = 0; parent < node.ParentCount; ++parent)
            {
                uint cluster = Hierarchy[asset.HierarchyIndexOffset + node.FirstParent + parent];
                TraversalQueue[QueueBase + cluster] = 0;
            }
            for (uint child = 0; child < node.ChildCount; ++child)
            {
                uint cluster = Hierarchy[asset.HierarchyIndexOffset + node.FirstChild + child];
                TraversalQueue[QueueBase + cluster] = 1;
            }
        }
        AllMemoryBarrierWithGroupSync();
    }
    uint localCulled = 0u;
    for (uint index = lane; index < asset.ClusterCount; index += 64)
    {
        if (TraversalQueue[QueueBase + index] == 0)
        {
            continue;
        }
        VirtualGeometryGPUCluster cluster = Clusters[asset.ClusterOffset + index];
        float4 sphere = WorldSphereCached(cluster.Bounds, instance, cullCache);
        if ((EnableFrustum == 0 || !FrustumCull(sphere)) && !OcclusionCullCached(sphere, cullCache) &&
            !ConeCullCached(cluster, instance, cullCache))
        {
            TraversalQueue[QueueBase + index] = 2;
            InterlockedAdd(OutputCount, 1);
        }
        else
        {
            ++localCulled;
        }
    }
    StatWaveSum(20, localCulled);
    AllMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        Accepted = Reserve(4, OutputCount, Capacity, OutputBase);
        OutputCount = 0;
        Success[object] = Accepted;
        if (Accepted == 0)
        {
            Stat(12);
        }
        else
        {
            Stat(16);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (Accepted == 0)
    {
        return;
    }
    uint localTriangles = 0u;
    for (uint index = lane; index < asset.ClusterCount; index += 64)
    {
        if (TraversalQueue[QueueBase + index] != 2)
        {
            continue;
        }
        uint offset;
        InterlockedAdd(OutputCount, 1, offset);
        VisibleVirtualCluster record;
        record.InstanceIndex = selected.x;
        record.ClusterIndex = asset.ClusterOffset + index;
        record.MaterialIndex = instance.MaterialIndex;
        record.Flags = assetId;
        Visible[OutputBase + offset] = record;
        VirtualGeometryGPUCluster cluster = Clusters[record.ClusterIndex];
        // ルートも細分化した子も PageResident が成功したときに使用ビットを立てている。
        localTriangles += cluster.TriangleCount;
        Stat(32 + cluster.Level * 4);
    }
    StatWaveSum(24, localTriangles);
}

[numthreads(64, 1, 1)] void Traverse(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    uint object = group.x + group.y * 65535u;
    if (object >= min(ObjectCount.Load(0), ObjectCapacity) || Enabled == 0)
    {
        return;
    }
    uint4 selected = Objects[object];
    GPUInstanceData instance = Instances[selected.x];
    uint assetId = instance.VirtualGeometryAssetIndex;
    if (assetId >= AssetCount || (instance.Flags & 12u) != 4u || instance.MaterialIndex >= MaterialCount)
    {
        return;
    }
    uint materialFlags = Materials.Load(instance.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40);
    // 初期のネイティブ経路では、アルファテストと両面のラスター分類を除く。
    if ((materialFlags & 6u) != 0)
    {
        return;
    }
    uint surfaceFlags = Materials.Load(instance.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 64 + 149 * 16 + 12);
    if ((surfaceFlags & 3u) != 0 || ((surfaceFlags >> 2) & 3u) != 0)
    {
        return;
    }
    VirtualGeometryGPUAsset asset = Assets[assetId];
    if ((asset.Flags & 1u) == 0)
    {
        return;
    }
    if (lane == 0)
    {
        Accepted = Reserve(0, asset.GroupCount, StateCapacity, StateBase) &&
                   Reserve(8, asset.ClusterCount, StateCapacity, QueueBase);
        QueueCount = 0;
        QueueCursor = 0;
        OutputCount = 0;
        if (Accepted == 0)
        {
            Stat(12);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (Accepted == 0)
    {
        return;
    }

    // グループ内で共通のインスタンス情報・履歴ヘッダー・予測カメラ位置をループ前に 1 回だけ準備する。
    const VGInstanceCullCache cullCache = BuildVGInstanceCullCache(instance);
    const float displacementError = abs(cullCache.DisplacementScale);
    const float errorScale = cullCache.MaxScale * ProjectionPixels;
    bool instanceHasHistory = false;
    uint historyBase = 0u;
    uint historyLimit = 0u;
    uint historyEpoch = 0u;
    if (HysteresisEnabled != 0u && selected.x < HistorySlots && ForceLevel < 0)
    {
        const uint4 identity = HistoryHeaders[selected.x * 2u];
        const uint4 layout = HistoryHeaders[selected.x * 2u + 1u];
        historyBase = identity.w;
        historyLimit = layout.x;
        historyEpoch = layout.y;
        instanceHasHistory = identity.z == assetId && historyBase < HistoryCapacity;
    }
    const bool predictivePrefetch =
        OrthographicProjection == 0u && StreamingPadding.y != 0u && (asset.Flags & 2u) != 0u;
    float3 predictedCameraPos = Camera.xyz;
    if (predictivePrefetch)
    {
        const uint packed = StreamingPadding.x;
        const float3 direction =
            normalize(float3(packed & 1023u, (packed >> 10) & 1023u, (packed >> 20) & 1023u) / 1023.0f * 2.0f - 1.0f);
        predictedCameraPos = Camera.xyz + direction * Camera.w;
    }

    // 走査前に、グループ内で整合したカットを確立する。詳細グループの要求は、
    // 分割された親集合も含め、参照する全ての祖先へ伝播する。
    uint localTransitions = 0u;
    for (uint index = lane; index < asset.GroupCount; index += 64)
    {
        VirtualGeometryGPUGroup node = Groups[asset.GroupOffset + index];
        float4 sphere = WorldSphereCached(node.Bounds, instance, cullCache);
        float distance = max(length(sphere.xyz - Camera.xyz) - sphere.w, 1e-6f);
        // ディスプレイスメントは平らな面でも起伏を作る。単純化の誤差だけで粗い階層を選ぶと、
        // テッセレーションの元になる三角形が大きすぎて高さマップの細部が出ないので、振幅を誤差に加える。
        float projectedError = (node.MaxError + displacementError) * errorScale;
        float errorPixels = OrthographicProjection != 0u ? projectedError : projectedError / distance;
        float threshold = TargetPixels;
        uint previous = 0u;
        bool hasHistory = instanceHasHistory && index < historyLimit && index < HistoryCapacity - historyBase;
        if (hasHistory)
        {
            previous = LodHistory[historyBase + index];
            if ((previous >> 1) == historyEpoch && historyEpoch != 0u)
            {
                threshold *= (previous & 1u) != 0u ? (1.0f - HysteresisFraction) : (1.0f + HysteresisFraction);
            }
        }
        bool refine = ForceLevel >= 0 ? node.Level >= (uint)ForceLevel : errorPixels > threshold;
        if (predictivePrefetch && !refine)
        {
            float predictedDistance = max(length(sphere.xyz - predictedCameraPos) - sphere.w, 1e-6f);
            float predictedError = node.MaxError * errorScale / predictedDistance;
            if (predictedError > threshold)
            {
                for (uint child = 0; child < node.ChildCount; ++child)
                {
                    RequestPage(
                        asset,
                        Clusters[asset.ClusterOffset + Hierarchy[asset.HierarchyIndexOffset + node.FirstChild + child]],
                        true);
                }
            }
        }
        if (hasHistory)
        {
            LodHistory[historyBase + index] = (historyEpoch << 1) | (refine ? 1u : 0u);
            if ((previous >> 1) == historyEpoch && ((previous & 1u) != 0u) != refine)
            {
                ++localTransitions;
            }
        }
        GroupStates[StateBase + index] = refine ? 1u : 0u;
    }
    const uint waveTransitions = WaveActiveSum(localTransitions);
    if (WaveIsFirstLane() && waveTransitions != 0u)
    {
        uint unused;
        TemporalCounters.InterlockedAdd(16, waveTransitions, unused);
    }
    AllMemoryBarrierWithGroupSync();
    uint hierarchyLevels = (asset.Flags >> 8) & 63u;
    for (uint level = 0; level < hierarchyLevels; ++level)
    {
        for (uint index = lane; index < asset.GroupCount; index += 64)
        {
            VirtualGeometryGPUGroup node = Groups[asset.GroupOffset + index];
            if (node.Level != level || GroupStates[StateBase + index] == 0)
            {
                continue;
            }
            for (uint parent = 0; parent < node.ParentCount; ++parent)
            {
                uint cluster = Hierarchy[asset.HierarchyIndexOffset + node.FirstParent + parent];
                uint consumer = Clusters[asset.ClusterOffset + cluster].GroupIndex;
                if (consumer != 0xffffffffu)
                {
                    uint unused;
                    InterlockedOr(GroupStates[StateBase + consumer], 1, unused);
                }
            }
        }
        AllMemoryBarrierWithGroupSync();
    }
    if ((asset.Flags & 2u) != 0)
    {
        ResidentCut(asset, instance, cullCache, selected, assetId, object, lane);
        return;
    }
    // bit 1 は展開済みの生成グループを示し、共有ルートが各子集合を
    // 一度だけキューへ追加する。各クラスターは永続キューへ一度だけ入る。
    for (uint root = lane; root < asset.RootCount; root += 64)
    {
        uint offset;
        InterlockedAdd(QueueCount, 1, offset);
        TraversalQueue[QueueBase + offset] = Roots[asset.RootOffset + root];
    }
    AllMemoryBarrierWithGroupSync();
    uint localCulled = 0u;
    while (QueueCursor < QueueCount)
    {
        uint begin = QueueCursor;
        uint end = min(begin + 64, QueueCount);
        if (begin + lane < end)
        {
            CurrentClusters[lane] = TraversalQueue[QueueBase + begin + lane];
        }
        // レーン 0 がカーソルを進める前に、全ウェーブが同じカーソルのスナップショットを取る必要がある。
        GroupMemoryBarrierWithGroupSync();
        if (lane == 0)
        {
            QueueCursor = end;
        }
        GroupMemoryBarrierWithGroupSync();
        if (begin + lane < end)
        {
            uint index = CurrentClusters[lane];
            VirtualGeometryGPUCluster cluster = Clusters[asset.ClusterOffset + index];
            uint producer = cluster.GeneratingGroupIndex;
            bool expand = false;
            if (producer != 0xffffffffu)
            {
                expand = (GroupStates[StateBase + producer] & 1u) != 0;
            }
            if (expand)
            {
                uint old;
                InterlockedOr(GroupStates[StateBase + producer], 2u, old);
                if ((old & 2u) == 0)
                {
                    VirtualGeometryGPUGroup node = Groups[asset.GroupOffset + producer];
                    float4 sphere = WorldSphereCached(node.Bounds, instance, cullCache);
                    // グループの境界は全子孫を覆い、部分木全体を除外できる。
                    if ((EnableFrustum == 0 || !FrustumCull(sphere)) && !OcclusionCullCached(sphere, cullCache))
                    {
                        uint offset;
                        InterlockedAdd(QueueCount, node.ChildCount, offset);
                        for (uint child = 0; child < node.ChildCount; ++child)
                        {
                            TraversalQueue[QueueBase + offset + child] =
                                Hierarchy[asset.HierarchyIndexOffset + node.FirstChild + child];
                        }
                    }
                    else
                    {
                        ++localCulled;
                    }
                }
            }
            else
            {
                float4 sphere = WorldSphereCached(cluster.Bounds, instance, cullCache);
                if ((EnableFrustum == 0 || !FrustumCull(sphere)) && !OcclusionCullCached(sphere, cullCache) &&
                    !ConeCullCached(cluster, instance, cullCache))
                {
                    // 読み取りカーソルの後方で、その場で詰め直す。この先頭領域をいずれかのレーンが
                    // 上書きする前に、キューのエントリーは共有メモリーへ保持する。
                    uint output;
                    InterlockedAdd(OutputCount, 1, output);
                    TraversalQueue[QueueBase + output] = index;
                }
                else
                {
                    ++localCulled;
                }
            }
        }
        AllMemoryBarrierWithGroupSync();
    }
    StatWaveSum(20, localCulled);
    if (lane == 0)
    {
        Accepted = Reserve(4, OutputCount, Capacity, OutputBase);
        Success[object] = Accepted;
        if (Accepted == 0)
        {
            Stat(12);
        }
        else
        {
            Stat(16);
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (Accepted == 0)
    {
        return;
    }
    uint localTriangles = 0u;
    for (uint output = lane; output < OutputCount; output += 64)
    {
        uint index = TraversalQueue[QueueBase + output];
        VisibleVirtualCluster record;
        record.InstanceIndex = selected.x;
        record.ClusterIndex = asset.ClusterOffset + index;
        record.MaterialIndex = instance.MaterialIndex;
        record.Flags = assetId;
        Visible[OutputBase + output] = record;
        VirtualGeometryGPUCluster cluster = Clusters[record.ClusterIndex];
        localTriangles += cluster.TriangleCount;
        Stat(32 + cluster.Level * 4);
    }
    StatWaveSum(24, localTriangles);
}

// 完全な常駐カットは、ネイティブへの振り分けを公開する前に Capacity で制限済み。
// 各区画は Capacity 個のエントリーを持つため、分割してもあふれない。
[numthreads(64, 1, 1)] void Partition(uint3 id : SV_DispatchThreadID)
{
    const bool active = id.x < Statistics.Load(4);
    VisibleVirtualCluster record = (VisibleVirtualCluster)0;
    bool occluded = false;
    if (active)
    {
        record = Visible[id.x];
        const GPUInstanceData instance = Instances[record.InstanceIndex];
        const VGInstanceCullCache cullCache = BuildVGInstanceCullCache(instance);
        const float4 sphere = WorldSphereCached(Clusters[record.ClusterIndex].Bounds, instance, cullCache);
        occluded = OcclusionCullCached(sphere, cullCache);
    }

    const bool deferRecord = active && occluded;
    const bool emitFirst = active && !occluded;
    const uint waveDeferred = WaveActiveCountBits(deferRecord);
    if (waveDeferred != 0u)
    {
        uint deferredBase = 0u;
        if (WaveIsFirstLane())
        {
            TemporalCounters.InterlockedAdd(0, waveDeferred, deferredBase);
        }
        deferredBase = WaveReadLaneFirst(deferredBase);
        if (deferRecord)
        {
            Deferred[deferredBase + WavePrefixCountBits(deferRecord)] = record;
        }
    }
    const uint waveVisible = WaveActiveCountBits(emitFirst);
    if (waveVisible != 0u)
    {
        uint firstBase = 0u;
        uint combinedBase = 0u;
        if (WaveIsFirstLane())
        {
            TemporalCounters.InterlockedAdd(4, waveVisible, firstBase);
            TemporalCounters.InterlockedAdd(516, waveVisible, combinedBase);
        }
        firstBase = WaveReadLaneFirst(firstBase);
        combinedBase = WaveReadLaneFirst(combinedBase);
        if (emitFirst)
        {
            const uint laneOffset = WavePrefixCountBits(emitFirst);
            FirstVisible[firstBase + laneOffset] = record;
            CombinedVisible[combinedBase + laneOffset] = record;
        }
    }
}

[numthreads(64, 1, 1)] void Retest(uint3 id : SV_DispatchThreadID)
{
    const bool active = id.x < TemporalCounters.Load(0);
    VisibleVirtualCluster record = (VisibleVirtualCluster)0;
    bool emitSecond = false;
    if (active)
    {
        record = Deferred[id.x];
        const GPUInstanceData instance = Instances[record.InstanceIndex];
        const VGInstanceCullCache cullCache = BuildVGInstanceCullCache(instance);
        const float4 sphere = WorldSphereCached(Clusters[record.ClusterIndex].Bounds, instance, cullCache);
        emitSecond = !OcclusionCullCached(sphere, cullCache);
    }
    const uint waveVisible = WaveActiveCountBits(emitSecond);
    if (waveVisible != 0u)
    {
        uint secondBase = 0u;
        uint combinedBase = 0u;
        if (WaveIsFirstLane())
        {
            TemporalCounters.InterlockedAdd(260, waveVisible, secondBase);
            TemporalCounters.InterlockedAdd(516, waveVisible, combinedBase);
        }
        secondBase = WaveReadLaneFirst(secondBase);
        combinedBase = WaveReadLaneFirst(combinedBase);
        if (emitSecond)
        {
            const uint laneOffset = WavePrefixCountBits(emitSecond);
            SecondVisible[secondBase + laneOffset] = record;
            CombinedVisible[combinedBase + laneOffset] = record;
        }
    }
}[numthreads(1, 1, 1)] void BuildTemporalArguments()
{
    for (uint phase = 0; phase < 3; ++phase)
    {
        uint count = TemporalCounters.Load(phase * 256 + 4);
        uint x = min(count, 65535u);
        TemporalArguments.Store3(phase * 12, uint3(x, count ? (count + x - 1) / max(x, 1u) : 1, 1));
    }
}

