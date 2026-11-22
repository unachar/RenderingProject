#include "GPUVisibilityCommon.hlsli"

// AABB 全体を 1 ピクセル拡張して覆う。投影が不確かな場合は可視として扱う。
bool ProjectBounds(GPUInstanceData instance, out float2 minimum, out float2 maximum, out float nearest)
{
    minimum = 1.0f;
    maximum = 0.0f;
    nearest = 0.0f;
    const float4 clipCenter = mul(float4(instance.BoundsCenter.xyz, 1.0f), PreviousViewProjection);
    const float4 clipAxisX = PreviousViewProjection[0] * instance.BoundsExtents.x;
    const float4 clipAxisY = PreviousViewProjection[1] * instance.BoundsExtents.y;
    const float4 clipAxisZ = PreviousViewProjection[2] * instance.BoundsExtents.z;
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
    [unroll] for (uint corner = 0; corner < 8; ++corner)
    {
        const float4 clip = corners[corner];
        if (!all(isfinite(clip)) || clip.w <= 0.00001f || clip.z <= 0.0f || clip.z >= clip.w)
        {
            return false;
        }
        const float3 ndc = clip.xyz / clip.w;
        const float2 uv = ndc.xy * float2(0.5f, -0.5f) + 0.5f;
        minimum = min(minimum, uv);
        maximum = max(maximum, uv);
        nearest = max(nearest, ndc.z);
    }
    minimum -= 1.0f / HiZSize;
    maximum += 1.0f / HiZSize;
    return all(minimum >= 0.0f) && all(maximum < 1.0f) && all(maximum >= minimum);
}

bool Occluded(float2 minimum, float2 maximum, float nearest)
{
    uint width, height, mipCount;
    uint mip = 0;
    uint2 first, last;
    // 矩形が触れる全テクセルを読み取り、角のサンプル間に穴を残さない。
    [loop] for (; mip < HiZMips; ++mip)
    {
        gHiZ.GetDimensions(mip, width, height, mipCount);
        first = min((uint2)floor(minimum * float2(width, height)), uint2(width - 1, height - 1));
        last = min((uint2)floor(maximum * float2(width, height)), uint2(width - 1, height - 1));
        if (all(last - first <= 1))
        {
            break;
        }
    }
    if (mip >= HiZMips)
    {
        return false;
    }
    float farthest = 1;
    [loop] for (uint y = first.y; y <= last.y; ++y)
    {
        [loop] for (uint x = first.x; x <= last.x; ++x)
        {
            float depth = gHiZ.Load(int3(x, y, mip));
            if (!isfinite(depth))
            {
                return false;
            }
            farthest = min(farthest, depth);
        }
    }
    return nearest < farthest - max(DepthBias, 0);
}

[numthreads(64, 1, 1)] void Reset(uint3 id : SV_DispatchThreadID) {
    if (id.x < 16)
    {
        gStatistics.Store(id.x * 4, 0);
    }
}[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    uint slot = id.x;
    if (slot >= Slots)
    {
        return;
    }
    GPUInstanceData instance = gInstances[slot];
    uint4 history = gHistory[slot];
    if (ResetHistory != 0 || history.y != instance.Entity || history.z != instance.MeshIndex ||
        history.w != instance.LODGroupIndex)
    {
        gHistory[slot] = uint4(0xffffffffu, instance.Entity, instance.MeshIndex, instance.LODGroupIndex);
    }
    uint4 result = uint4(slot, instance.MeshIndex, 0, 0);
    if ((instance.Flags & 5u) != 5u || instance.MeshIndex >= MeshCount)
    {
        gResult[slot] = result;
        return;
    }
    if (gGeometry[instance.MeshIndex].w == 0)
    {
        gResult[slot] = result;
        return;
    }
    uint unused;
    gStatistics.InterlockedAdd(0, 1, unused);
    if (gFrustum[slot] == 0)
    {
        result.w = 2;
        gStatistics.InterlockedAdd(4, 1, unused);
    }
    else if ((instance.Flags & GPU_INSTANCE_IMPOSTOR_READY) != 0u && instance.LodDistances.w > 0.0f &&
             dot(mul(float4(GpuInstanceImpostorCenter(instance), 1.0f), View).xyz,
                 mul(float4(GpuInstanceImpostorCenter(instance), 1.0f), View).xyz) >=
                 instance.LodDistances.w * instance.LodDistances.w)
    {
        // w = 4：視錐台内で、切替距離より遠い → メッシュは描かずインポスターで描く。
        // 判定はここ1か所だけ。ImpostorCullCS はこの結果を読んでインポスターを追加する。
        result.w = 4;
    }
    else
    {
        result.w = 1;
        gStatistics.InterlockedAdd(8, 1, unused);
        // 動的な形状や移動する変換には古い深度を使わない。
        bool stationary = all(instance.World[0] == instance.PreviousWorld[0]) &&
                          all(instance.World[1] == instance.PreviousWorld[1]) &&
                          all(instance.World[2] == instance.PreviousWorld[2]) &&
                          all(instance.World[3] == instance.PreviousWorld[3]);
        float2 minimum, maximum;
        float nearest;
        // ネイティブの走査が時間方向のオクルージョンと再検査候補を管理する。
        // ここでインスタンスを取り除くと、可視状態へ復帰できなくなる。
        bool native = NativeHierarchy != 0 && (instance.Flags & 16u) != 0;
        if (!native && EnableOcclusion != 0 && stationary && (instance.Flags & 8u) == 0 &&
            ProjectBounds(instance, minimum, maximum, nearest))
        {
            gStatistics.InterlockedAdd(12, 1, unused);
            if (Occluded(minimum, maximum, nearest))
            {
                result.w = 3;
                gStatistics.InterlockedAdd(16, 1, unused);
            }
        }
    }
    gResult[slot] = result;
}

