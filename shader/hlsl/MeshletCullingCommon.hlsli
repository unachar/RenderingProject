#include "MeshletCommon.hlsli"
StructuredBuffer<GPUInstanceData> Instances : register(t0);
StructuredBuffer<uint4> Objects : register(t1);
StructuredBuffer<uint4> Ranges : register(t2);
StructuredBuffer<ClusterRecord> Clusters : register(t3);
StructuredBuffer<MeshletBounds> Bounds : register(t4);
StructuredBuffer<MeshletRecord> Meshlets : register(t5);
ByteAddressBuffer ObjectCount : register(t6);
ByteAddressBuffer OriginalCommands : register(t7);
ByteAddressBuffer Materials : register(t8);
RWStructuredBuffer<uint4> Candidates : register(u0); // インスタンス、メッシュレット、理由、クラスター。
RWStructuredBuffer<uint2> Visible : register(u1);
RWByteAddressBuffer Statistics : register(u2);
RWByteAddressBuffer Arguments : register(u3);
RWByteAddressBuffer FallbackCommands : register(u4);
Texture2D<float> HiZ : register(t9);
StructuredBuffer<uint> NativeSuccess : register(t10);

cbuffer CullParameters : register(b0)
{
    row_major float4x4 VP;
    row_major float4x4 PreviousVP;
    float4 Camera;
    uint Capacity, ObjectCapacity, MeshCount, MaterialCount;
    uint EnableFrustum, EnableCone, EnableOcclusion, EnableClusters;
    float Bias;
    float2 HiZSize;
    uint HiZMips;
};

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

struct InstanceCullCache
{
    float DisplacementScale;
    float MaxScale;
    bool ConeCullAllowed;
    bool StaticForOcclusion;
};

InstanceCullCache BuildInstanceCullCache(GPUInstanceData instance)
{
    InstanceCullCache cache;
    cache.DisplacementScale = 0.0f;
    bool doubleSided = false;
    if (instance.MaterialIndex < MaterialCount)
    {
        cache.DisplacementScale = LoadSceneDisplacement(Materials, instance.MaterialIndex).y;
        doubleSided = (Materials.Load(instance.MaterialIndex * GPU_SCENE_MATERIAL_STRIDE + 40) & 4u) != 0u;
    }

    float3 a = instance.World[0].xyz;
    float3 b = instance.World[1].xyz;
    float3 c = instance.World[2].xyz;
    const float dotAA = dot(a, a);
    const float dotBB = dot(b, b);
    const float dotCC = dot(c, c);
    const float dotAB = dot(a, b);
    const float dotAC = dot(a, c);
    const float dotBC = dot(b, c);
    const float ab = abs(dotAB);
    const float ac = abs(dotAC);
    const float bc = abs(dotBC);
    cache.MaxScale = sqrt(max(dotAA + ab + ac, max(dotBB + ab + bc, dotCC + ac + bc)));

    cache.ConeCullAllowed = false;
    if (EnableCone != 0u && instance.MaterialIndex < MaterialCount && !doubleSided && cache.DisplacementScale == 0.0f)
    {
        const float3 lengths = sqrt(float3(dotAA, dotBB, dotCC));
        const float minLen = min(lengths.x, min(lengths.y, lengths.z));
        const float maxLen = max(lengths.x, max(lengths.y, lengths.z));
        if (minLen >= 1e-6f && dot(cross(a, b), c) > 0.0f && (maxLen - minLen) <= 1e-4f * lengths.x)
        {
            const float invXY = rcp(lengths.x * lengths.y);
            const float invXZ = rcp(lengths.x * lengths.z);
            const float invYZ = rcp(lengths.y * lengths.z);
            if (ab * invXY + ac * invXZ + bc * invYZ <= 1e-4f)
            {
                cache.ConeCullAllowed = true;
            }
        }
    }

    cache.StaticForOcclusion = false;
    if (EnableOcclusion != 0u && (instance.Flags & 8u) == 0u)
    {
        cache.StaticForOcclusion =
            all(instance.World[0] == instance.PreviousWorld[0]) &&
            all(instance.World[1] == instance.PreviousWorld[1]) &&
            all(instance.World[2] == instance.PreviousWorld[2]) &&
            all(instance.World[3] == instance.PreviousWorld[3]);
    }
    return cache;
}

float MaximumInstanceScale(GPUInstanceData instance)
{
    const float3 a = instance.World[0].xyz;
    const float3 b = instance.World[1].xyz;
    const float3 c = instance.World[2].xyz;
    const float ab = abs(dot(a, b));
    const float ac = abs(dot(a, c));
    const float bc = abs(dot(b, c));
    return sqrt(max(dot(a, a) + ab + ac, max(dot(b, b) + ab + bc, dot(c, c) + ac + bc)));
}

float4 SphereWorldCached(MeshletBounds bounds, GPUInstanceData instance, InstanceCullCache cache)
{
    float3 localCenter = bounds.Center;
    float localRadius = bounds.Radius;
    if (cache.DisplacementScale != 0.0f)
    {
        if ((instance.Flags & GPU_INSTANCE_CHUNK_PLANE) != 0u)
        {
            localCenter.y += 0.5f * cache.DisplacementScale;
            localRadius += 1.35f * abs(cache.DisplacementScale);
        }
        else
        {
            localRadius += 1.15f * abs(cache.DisplacementScale);
        }
    }
    const float3 center = mul(float4(localCenter, 1.0f), instance.World).xyz;
    return float4(center, localRadius * cache.MaxScale);
}

float4 SphereWorld(MeshletBounds bounds, GPUInstanceData instance)
{
    return SphereWorldCached(bounds, instance, BuildInstanceCullCache(instance));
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
    [unroll] for (uint i = 0; i < 6; ++i)
    {
        if (dot(float4(sphere.xyz, 1.0f), planes[i]) < -sphere.w * length(planes[i].xyz))
        {
            return true;
        }
    }
    return false;
}

bool ConeCullCached(MeshletBounds bounds, float4 sphere, GPUInstanceData instance, InstanceCullCache cache)
{
    if (!cache.ConeCullAllowed || bounds.ConeCutoff >= 1.0f)
    {
        return false;
    }
    // 正射影では位置によらず clip.w が一定。VP[3].w にはビューの平行移動も含まれる。
    if (all(float3(VP[0].w, VP[1].w, VP[2].w) == 0.0f))
    {
        // 正射影の符号付き面積はローカル法線とクリップ X・Y 列の外積との内積に比例する。
        // MeshNodeBackFacing と同じ向きで、視点の移動・ジッター・深度の向きには依存しない。
        const float3x3 clip = mul((float3x3)instance.World, (float3x3)VP);
        const float3 ray = cross(clip._m00_m10_m20, clip._m01_m11_m21);
        const float scale = length(ray);
        // 無効な投影・ほぼ潰れた軸では棄却しない。境界では法線コーンの丸め誤差に余裕を持たせる。
        return VP[3].w == 1.0f && scale > 1e-15f && asuint(scale) < 0x7f800000u &&
               dot(bounds.ConeAxis, ray) > (bounds.ConeCutoff + 1e-3f) * scale;
    }
    float3 delta = sphere.xyz - Camera.xyz;
    float distance = length(delta);
    if (distance <= sphere.w + 1e-5f)
    {
        return false;
    }
    float3 axis = normalize(mul(bounds.ConeAxis, (float3x3)instance.World));
    // 境界球で、全三角形にわたる透視投影の変化を考慮する。
    return dot(axis, delta) > bounds.ConeCutoff * distance + sphere.w + 1e-5f * distance;
}

bool ConeCull(MeshletBounds bounds, float4 sphere, GPUInstanceData instance)
{
    return ConeCullCached(bounds, sphere, instance, BuildInstanceCullCache(instance));
}

bool OcclusionCullCached(float4 sphere, InstanceCullCache cache)
{
    if (!cache.StaticForOcclusion)
    {
        return false;
    }
    const float4 clipCenter = mul(float4(sphere.xyz, 1.0f), PreviousVP);
    const float4 clipAxisX = PreviousVP[0] * sphere.w;
    const float4 clipAxisY = PreviousVP[1] * sphere.w;
    const float4 clipAxisZ = PreviousVP[2] * sphere.w;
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
    [unroll] for (uint i = 0; i < 8; ++i)
    {
        const float4 clip = corners[i];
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
    // 投影矩形から開始 mip を推定し、全体が 2x2 テクセルに収まるまで粗くする。
    const float2 rectPixels = (maximum - minimum) * HiZSize;
    const float maxExtent = max(rectPixels.x, rectPixels.y);
    uint startMip = maxExtent > 1.0f ? min((uint)ceil(log2(maxExtent)), max(HiZMips, 1u) - 1u) : 0u;
    if (startMip > 0u)
    {
        --startMip;
    }
    // t9 は mip 0 からの全段 SRV。OcclusionCulling::BuildPyramid と同じく、
    // 奇数辺は切り捨て、先に 1 になった辺はそのまま維持する。
    const uint2 baseSize = (uint2)HiZSize;
    uint mip = startMip;
    uint2 first = 0u;
    uint2 last = 0u;
    [loop] for (; mip < HiZMips; ++mip)
    {
        const uint2 size = max(baseSize >> mip, 1u);
        // 画面内の非負 UV のみなので、整数変換の切り捨てが floor と一致する。
        first = min((uint2)(minimum * float2(size)), size - 1u);
        last = min((uint2)(maximum * float2(size)), size - 1u);
        if (all(last - first <= 1u))
        {
            break;
        }
    }
    if (mip == HiZMips)
    {
        return false;
    }
    // reverse-Z: 1 テクセルでも手前を覆わないなら、残りの最小値を調べても棄却できない。
    // 比較式は従来の min(1, 全深度) - bias のまま、境界で加算側の丸めに変えない。
    const float bias = max(Bias, 0.0f);
    [loop] for (uint y = first.y; y <= last.y; ++y)
    {
        [loop] for (uint x = first.x; x <= last.x; ++x)
        {
            const float depth = HiZ.Load(int3(x, y, mip));
            const bool occludes = nearest < min(depth, 1.0f) - bias;
            if (!isfinite(depth) || !occludes)
            {
                return false;
            }
        }
    }
    return true;
}

bool OcclusionCull(float4 sphere, GPUInstanceData instance)
{
    return OcclusionCullCached(sphere, BuildInstanceCullCache(instance));
}
