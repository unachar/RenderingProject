// エンティティ単位の GPU カリング（GpuObjectCulling が実行時にコンパイル）。
// CPU の個別描画経路（スプライト・メッシュ・影・Velocity）は、この結果を SetPredication で参照し、
// 見えない物の描画を GPU 側で破棄する。CPU は可視判定を行わない。
struct ObjectRecord
{
    row_major float4x4 World;
    float4 LocalCenter;  // w: asfloat(フラグ) bit0 = カメラ用境界あり, bit1 = 影を落とす
    float4 LocalExtents; // w: per-object camera draw distance
    float4 ShadowSphere; // ワールド空間の境界球（影パス用）
};

StructuredBuffer<ObjectRecord> Objects : register(t0);
RWStructuredBuffer<uint2> Predicates : register(u0); // x != 0 で描画

cbuffer ObjectCullConstants : register(b0)
{
    float4 Planes[6];
    float4 CameraPositionPixelScale; // xyz: カメラ位置, w: 画面サイズ係数
    uint ObjectCount;
    uint OutputOffset; // uint2 単位
    uint Mode;         // 0 = カメラ, 1 = 影
    uint Flags;        // bit0 = 視錐台, bit1 = 画面サイズ
    float MinPixels;
    float MaxDistance;
    float2 Padding;
};

uint TestCamera(uint objectIndex)
{
    // Read flags first so unbounded objects skip loading the 64-byte World matrix.
    const float4 localCenter = Objects[objectIndex].LocalCenter;
    const uint flags = asuint(localCenter.w);
    if ((flags & 1u) == 0u)
    {
        return 1u; // 境界なし：常に描く（以前の CPU 判定と同じ）
    }

    const row_major float4x4 world = Objects[objectIndex].World;
    const float4 localExtents = Objects[objectIndex].LocalExtents;
    const float3 center = mul(float4(localCenter.xyz, 1.0f), world).xyz;
    const float3 extents = abs(world[0].xyz) * localExtents.x +
                           abs(world[1].xyz) * localExtents.y +
                           abs(world[2].xyz) * localExtents.z;

    if ((Flags & 1u) != 0u)
    {
        [unroll] for (uint i = 0; i < 6; ++i)
        {
            const float distance = dot(Planes[i].xyz, center) + Planes[i].w;
            const float projected = dot(abs(Planes[i].xyz), extents);
            if (distance < -projected)
            {
                return 0u;
            }
        }
    }

    const float objectDistance = localExtents.w;
    const bool hasObjectDistance = objectDistance > 0.0f && isfinite(objectDistance);
    float drawDistance = MaxDistance;
    if (hasObjectDistance)
    {
        if (MaxDistance > 0.0f)
        {
            drawDistance = min(objectDistance, MaxDistance);
        }
        else
        {
            drawDistance = objectDistance;
        }
    }

    const float3 toCamera = center - CameraPositionPixelScale.xyz;
    if (hasObjectDistance)
    {
        const float3 offset = max(abs(toCamera) - extents, 0.0f);
        if (dot(offset, offset) > drawDistance * drawDistance)
        {
            return 0u;
        }
    }

    if ((Flags & 2u) != 0u || (!hasObjectDistance && drawDistance > 0.0f))
    {
        const float radiusSq = dot(extents, extents);
        const float distanceSq = dot(toCamera, toCamera);
        if (distanceSq > radiusSq)
        {
            const float radius = sqrt(radiusSq);
            const float distance = sqrt(distanceSq);
            if (!hasObjectDistance && drawDistance > 0.0f && distance - radius > drawDistance)
            {
                return 0u;
            }
            if ((Flags & 2u) != 0u && radius * CameraPositionPixelScale.w < MinPixels * distance)
            {
                return 0u;
            }
        }
    }
    return 1u;
}

uint TestShadow(uint objectIndex)
{
    // Shadow culling only needs flags and the precomputed world-space bounding sphere.
    const uint flags = asuint(Objects[objectIndex].LocalCenter.w);
    if ((flags & 2u) == 0u)
    {
        return 0u; // 影を落とさない物（以前の IsShadowCasterVisible と同じ）
    }

    const float4 shadowSphere = Objects[objectIndex].ShadowSphere;
    const float4 center = float4(shadowSphere.xyz, 1.0f);
    const float negativeRadius = -shadowSphere.w;
    [unroll] for (uint i = 0; i < 6; ++i)
    {
        if (dot(Planes[i], center) < negativeRadius)
        {
            return 0u;
        }
    }
    return 1u;
}

[numthreads(64, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= ObjectCount)
    {
        return;
    }

    uint visible = 0u;
    if (Mode == 0u)
    {
        visible = TestCamera(id.x);
    }
    else
    {
        visible = TestShadow(id.x);
    }
    Predicates[OutputOffset + id.x] = uint2(visible, 0u);
}
