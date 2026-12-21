// 常駐メッシュごとに軸に沿ったカードを 6 枚持ち、各カードは 16 x 16 テクセル。
groupshared float3 LumenMinimum[8];
groupshared float3 LumenMaximum[8];

[numthreads(64, 1, 1)] void LumenBuildBounds(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint4 work = LumenWork[group.x];
    ReflectionGeometry mesh = ReflectionMeshes[work.x];
    float3 minimum = 1e30f;
    float3 maximum = -1e30f;
    for (uint vertex = lane; vertex < work.z; vertex += 64)
    {
        uint offset = mesh.Layout.z + vertex * mesh.Layout.x;
        float3 position = asfloat(SceneVertices[NonUniformResourceIndex(work.x)].Load3(offset));
        position = mul(float4(position, 1), mesh.World).xyz;
        minimum = min(minimum, position);
        maximum = max(maximum, position);
    }
    // Wave 内の最小・最大を集約し、グループ同期を 6 回から 1 回へ削減する。
    float3 waveMin = WaveActiveMin(minimum);
    float3 waveMax = WaveActiveMax(maximum);
    uint waveLaneCount = WaveGetLaneCount();
    uint waveCount = (64u + waveLaneCount - 1u) / waveLaneCount;
    uint waveId = lane / waveLaneCount;
    if (WaveIsFirstLane())
    {
        LumenMinimum[waveId] = waveMin;
        LumenMaximum[waveId] = waveMax;
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane == 0)
    {
        float3 finalMinimum = LumenMinimum[0];
        float3 finalMaximum = LumenMaximum[0];
        for (uint waveIndex = 1; waveIndex < waveCount; ++waveIndex)
        {
            finalMinimum = min(finalMinimum, LumenMinimum[waveIndex]);
            finalMaximum = max(finalMaximum, LumenMaximum[waveIndex]);
        }
        LumenBounds bounds;
        bounds.Minimum = float4(finalMinimum - 0.002f, 0);
        bounds.Maximum = float4(finalMaximum + 0.002f, 0);
        LumenMeshBounds[work.y] = bounds;
    }
}

    [numthreads(8, 8, 1)] void LumenClear(uint3 id : SV_DispatchThreadID)
{
    if (id.x >= 96 || id.y >= LumenGrid.w * 16)
    {
        return;
    }
    LumenTotalRead[id.xy] = 0;
    LumenTotalWrite[id.xy] = 0;
    LumenIndirectRead[id.xy] = 0;
    LumenIndirectWrite[id.xy] = 0;
}

[numthreads(8, 8, 1)] void LumenCapture(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= 16) || id.z >= LumenCounts.y * 6)
    {
        return;
    }
    uint4 work = LumenWork[id.z / 6];
    uint face = id.z % 6;
    uint axis = face / 2;
    uint u = (axis + 1) % 3;
    uint v = (axis + 2) % 3;
    uint2 texel = id.xy + uint2(face * 16, work.y * 16);
    LumenTotalRead[texel] = LumenTotalWrite[texel] = 0;
    LumenIndirectRead[texel] = LumenIndirectWrite[texel] = 0;
    LumenBounds bounds = LumenMeshBounds[work.y];
    float3 extent = bounds.Maximum.xyz - bounds.Minimum.xyz;
    float3 origin = (bounds.Minimum.xyz + bounds.Maximum.xyz) * 0.5f;
    float2 uv = (id.xy + 0.5f) / 16;
    origin[u] = bounds.Minimum[u] + uv.x * extent[u];
    origin[v] = bounds.Minimum[v] + uv.y * extent[v];
    origin[axis] = (face & 1) == 0 ? bounds.Maximum[axis] + 0.01f : bounds.Minimum[axis] - 0.01f;
    float3 direction = 0;
    direction[axis] = (face & 1) == 0 ? -1 : 1;
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = 0;
    ray.TMax = extent[axis] + 0.02f;
    // マテリアルのキャプチャでは、周囲のメッシュを含め他のインスタンスを無視する。
    RayQuery<RAY_FLAG_FORCE_NON_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_GI);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
        if (query.CandidateType() == CANDIDATE_NON_OPAQUE_TRIANGLE && query.CandidateInstanceID() == work.x)
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }
    if (query.CommittedStatus() == COMMITTED_NOTHING)
    {
        // Hit texels replace all four attributes below. Only misses need the zero payload.
        LumenPosition[texel] = 0;
        LumenNormal[texel] = 0;
        LumenDiffuse[texel] = 0;
        LumenEmission[texel] = 0;
        return;
    }
    uint primitive = REFLECTION_COMMITTED_PRIMITIVE(query);
    float2 bary = query.CommittedTriangleBarycentrics();
    ReflectionGeometry mesh = ReflectionMeshes[work.x];
    float3 weights = float3(1 - bary.x - bary.y, bary);
    float3 normal = 0;
    float3 albedo = 0;
    float2 materialUv = 0;
    float3 trianglePosition[3];
    float2 triangleUv[3];
    bool hasProceduralAlbedo = mesh.Noise[0].Width != 0;
    bool loadVertexAlbedo = (mesh.Surface.w & 1u) == 0u;
    [unroll] for (uint corner = 0; corner < 3; ++corner)
    {
        uint vertex = LoadReflectionIndex(work.x, primitive * 3 + corner, mesh);
        uint offset = mesh.Layout.z + vertex * mesh.Layout.x;
        if (hasProceduralAlbedo)
        {
            trianglePosition[corner] =
                mul(float4(asfloat(SceneVertices[NonUniformResourceIndex(work.x)].Load3(offset)), 1), mesh.World).xyz;
        }
        else
        {
            trianglePosition[corner] = 0;
        }
        float2 cornerUv = asfloat(SceneVertices[NonUniformResourceIndex(work.x)].Load2(offset + 24));
        triangleUv[corner] = cornerUv;
        normal += asfloat(SceneVertices[NonUniformResourceIndex(work.x)].Load3(offset + 12)) * weights[corner];
        materialUv += cornerUv * weights[corner];
        if (loadVertexAlbedo)
        {
            albedo += asfloat(SceneVertices[NonUniformResourceIndex(work.x)].Load3(offset + 32)) * weights[corner];
        }
    }
    normal = normalize(mul(float4(normal, 0), mesh.NormalToWorld).xyz);
    if (dot(normal, direction) > 0)
    {
        normal = -normal;
    }
    if (!loadVertexAlbedo)
    {
        albedo = 1;
    }
    if (mesh.Material.z > 0.5f)
    {
        albedo *= SceneTextures[NonUniformResourceIndex(work.x)].SampleLevel(MaterialSampler, materialUv, 0).rgb;
    }
    if (mesh.Noise[0].Width != 0)
    {
        float2 footprint = 0;
        float2 d1 = triangleUv[1] - triangleUv[0], d2 = triangleUv[2] - triangleUv[0];
        float determinant = d1.x * d2.y - d1.y * d2.x;
        if (abs(determinant) > 1e-12f)
        {
            float3 e1 = trianglePosition[1] - trianglePosition[0], e2 = trianglePosition[2] - trianglePosition[0];
            float3 tangent = (e1 * d2.y - e2 * d1.y) / determinant;
            float3 bitangent = (e2 * d1.x - e1 * d2.x) / determinant;
            float uu = dot(tangent, tangent), vv = dot(bitangent, bitangent), uvDot = dot(tangent, bitangent);
            float gramDeterminant = uu * vv - uvDot * uvDot;
            float3 planeNormal = cross(e1, e2);
            float facing = dot(planeNormal, direction);
            if (gramDeterminant > 1e-20f && abs(facing) > 1e-12f)
            {
                float3 dx = 0, dy = 0;
                dx[u] = extent[u] / 16.0f;
                dy[v] = extent[v] / 16.0f;
                dx -= direction * (dot(planeNormal, dx) / facing);
                dy -= direction * (dot(planeNormal, dy) / facing);
                float3 gradientU = (vv * tangent - uvDot * bitangent) / gramDeterminant;
                float3 gradientV = (uu * bitangent - uvDot * tangent) / gramDeterminant;
                footprint = max(abs(float2(dot(gradientU, dx), dot(gradientV, dx))),
                                abs(float2(dot(gradientU, dy), dot(gradientV, dy))));
            }
        }
        albedo *= ProceduralTexture::CachedColorReadOnly(mesh.Noise[0], materialUv, footprint);
    }
    // 物理的な反射率の範囲外に設定された色について、フィードバックのエネルギーを制限する。
    float3 reflectance = saturate(albedo * mesh.BaseColor.rgb);
    LumenPosition[texel] = float4(origin + direction * query.CommittedRayT(), 1);
    LumenNormal[texel] = float4(normal, 1);
    LumenDiffuse[texel] = float4(reflectance, 1);
    LumenEmission[texel] = float4(SampleEmission(work.x, materialUv), 1);
}

float3 LumenCosineDirection(float3 normal, uint seed)
{
    float2 random = float2((seed & 65535) + 0.5f, (seed >> 16) + 0.5f) / 65536;
    float radius = sqrt(random.x);
    float angle = 6.2831853f * random.y;
    float3 tangent = normalize(cross(abs(normal.y) < 0.95f ? float3(0, 1, 0) : float3(1, 0, 0), normal));
    return tangent * (radius * cos(angle)) + cross(normal, tangent) * (radius * sin(angle)) +
           normal * sqrt(1 - random.x);
}

// ---------------------------------------------------------------------------------------------
// ワールド空間の放射輝度キャッシュ（Lumen モード）。GI ハッシュグリッドの格納領域は共有するが、キーに
// ソルトを加えて区別し、DXR GI のフォールバック経路の放射照度エントリーと混在させない。
// レイのヒット点における出射拡散放射輝度を格納する。プローブやサーフェスキャッシュのレイがキャッシュ済み
// セルにヒットした場合、マテリアル評価、ライトループ、反射先のシャドウレイを省く。
static const uint LUMEN_WORLD_SALT = 0xA511E9B3u;
static const uint LUMEN_WORLD_REFRESH = 8; // キャッシュへのヒットの N 回に 1 回はシェーディングし、セルを更新する

void LumenWorldCell(float3 position, float3 normal, out uint key, out uint bucket)
{
    CacheCell(position, normal, key, bucket);
    key = CacheHash(key ^ LUMEN_WORLD_SALT) | 1u;
    bucket = CacheHash(key ^ 0x9e3779b9u) & ((uint)CacheParameters.z - 1u);
}

float LumenWorldCellSize(float3 position)
{
    float distance = length(position - ReflectionCamera.xyz);
    float level = clamp(floor(log2(max(distance, 1.0f) / 8.0f)) + 1.0f, 0.0f, 12.0f);
    return CacheParameters.y * exp2(level);
}

struct LumenWorldAddress
{
    uint Key;
    uint Bucket;
    uint FirstFreeProbe; // バケットからの相対位置。空きなしなら kCacheProbes
    int Slot;            // 既存キーの絶対位置。未登録なら -1
};

// ResolveRadianceCache はセルごとに失効させる。空きの先にも同じキーが残り得るため、
// 再利用と強制更新のどちらでも、最初の空きを記録しつつ既存スロットを優先する。
void LumenWorldFind(inout LumenWorldAddress address, bool refresh)
{
    address.FirstFreeProbe = kCacheProbes;
    address.Slot = -1;
    if (CacheParameters.x < 0.5f)
    {
        return;
    }
    uint mask = (uint)CacheParameters.z - 1u;
    [loop] for (uint probe = 0; probe < kCacheProbes; ++probe)
    {
        uint slot = (address.Bucket + probe) & mask;
        uint stored;
        // 強制更新はシェーディング後。先頭が未使用なら、従来どおり 1 回の CAS だけで確保する。
        if (refresh && probe == 0u)
        {
            CacheKeys.InterlockedCompareExchange(slot * 4, 0u, address.Key, stored);
            if (stored == 0u)
            {
                address.Slot = (int)slot;
                return;
            }
        }
        else
        {
            stored = CacheKeys.Load(slot * 4);
        }
        if (stored == address.Key)
        {
            address.Slot = (int)slot;
            break;
        }
        if (stored == 0u || stored == kCacheTombstone)
        {
            address.FirstFreeProbe = min(address.FirstFreeProbe, probe);
            if (stored == 0u)
            {
                break;
            }
        }
    }
}

bool LumenWorldLookup(inout LumenWorldAddress address, out float3 radiance)
{
    LumenWorldFind(address, false);
    radiance = 0;
    if (address.Slot < 0)
    {
        return false;
    }
    float4 resolved = CacheResolved[address.Slot].Signal;
    radiance = resolved.rgb;
    // 数フレームの蓄積を必要とし、ノイズの多い単独サンプルを再利用しない。
    return resolved.w >= 2 && CacheAges.Load(address.Slot * 4) <= 8u && all(isfinite(resolved));
}

int LumenWorldClaim(LumenWorldAddress location)
{
    // キーの削除は後続の Resolve のみ。既存キーは直接更新し、空きは他レーンと競合し得るので CAS で確保する。
    if (location.Slot >= 0)
    {
        return location.Slot;
    }
    uint mask = (uint)CacheParameters.z - 1u;
    [loop] for (uint probe = location.FirstFreeProbe; probe < kCacheProbes; ++probe)
    {
        uint slot = (location.Bucket + probe) & mask;
        if (CacheClaimSlot(slot, location.Key))
        {
            return (int)slot;
        }
    }
    return -1;
}

void LumenWorldInsert(LumenWorldAddress location, float3 radiance, bool refresh)
{
    if (any(!isfinite(radiance)))
    {
        return;
    }
    if (refresh)
    {
        LumenWorldFind(location, true);
    }
    int found = LumenWorldClaim(location);
    if (found < 0)
    {
        return;
    }
    uint address = (uint)found * 32;
    uint3 value = (uint3)(min(max(radiance, 0), kCacheMaxIrradiance) * kCacheScale + 0.5f);
    uint ignored;
    CacheAccumulation.InterlockedAdd(address + 0, value.x, ignored);
    CacheAccumulation.InterlockedAdd(address + 4, value.y, ignored);
    CacheAccumulation.InterlockedAdd(address + 8, value.z, ignored);
    CacheAccumulation.InterlockedAdd(address + 12, 1u, ignored);
}

#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
// SM 6.10: CommittedTriangleObjectPositions() によりインデックス/頂点バッファへの
// NonUniformResourceIndex 参照 6 回を完全に省いて幾何法線を算出する。
float3 LumenHitNormalFromPositions(uint instance, BuiltInTrianglePositions triPos, float3 direction)
{
    ReflectionGeometry mesh = ReflectionMeshes[instance];
    float3 normal = cross(triPos.p1 - triPos.p0, triPos.p2 - triPos.p0);
    normal = mul(float4(normal, 0.0f), mesh.NormalToWorld).xyz;
    normal *= rsqrt(max(dot(normal, normal), 1e-20f));
    return dot(normal, direction) > 0.0f ? -normal : normal;
}
#endif

// ヒットした三角形の幾何法線（位置のみから算出）をレイの始点へ向ける。
float3 LumenHitNormal(uint instance, uint primitive, float3 direction)
{
    ReflectionGeometry mesh = ReflectionMeshes[instance];
    float3 corners[3];
    [unroll] for (uint corner = 0; corner < 3; ++corner)
    {
        uint vertex = LoadReflectionIndex(instance, primitive * 3 + corner, mesh);
        corners[corner] =
            asfloat(SceneVertices[NonUniformResourceIndex(instance)].Load3(mesh.Layout.z + vertex * mesh.Layout.x));
    }
    float3 normal = cross(corners[1] - corners[0], corners[2] - corners[0]);
    normal = mul(float4(normal, 0), mesh.NormalToWorld).xyz;
    normal *= rsqrt(max(dot(normal, normal), 1e-20f));
    return dot(normal, direction) > 0 ? -normal : normal;
}

float3 LumenIncomingDirection(float3 position, float3 normal, float3 direction, uint seed, out float hitDistance)
{
    RayDesc ray;
    ray.Origin = position + normal * SceneRayParameters.y;
    ray.Direction = direction;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = GiParameters.x;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_GI);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
    }
    hitDistance = ray.TMax;
    if (query.CommittedStatus() == COMMITTED_NOTHING)
    {
        return EvaluatePhysicalSkyFast(direction, 0.01f, false);
    }
    hitDistance = query.CommittedRayT();
    uint instance = query.CommittedInstanceID();
    uint primitive = REFLECTION_COMMITTED_PRIMITIVE(query);
    float3 hitPosition = ray.Origin + direction * hitDistance;
    // 近距離ヒットでは完全なシェーディングを行う。レイより大きいセルは接触部の照明をぼかし、光漏れを起こす。
    bool useWorld = CacheParameters.x > 0.5f && hitDistance > LumenWorldCellSize(hitPosition) * 2;
    LumenWorldAddress address = (LumenWorldAddress)0;
    bool refresh = false;
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
    BuiltInTrianglePositions hitObjectPositions = query.CommittedTriangleObjectPositions();
#endif
    if (useWorld)
    {
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
        float3 hitNormal = LumenHitNormalFromPositions(instance, hitObjectPositions, direction);
#else
        float3 hitNormal = LumenHitNormal(instance, primitive, direction);
#endif
        LumenWorldCell(hitPosition, hitNormal, address.Key, address.Bucket);
        float3 cached;
        refresh = (ReflectionHash(seed ^ 0x27d4eb2du) % LUMEN_WORLD_REFRESH) == 0;
        if (!refresh && LumenWorldLookup(address, cached))
        {
            return cached;
        }
    }
#if defined(USE_SM610_RT_POSITIONS) && (USE_SM610_RT_POSITIONS != 0)
    float3 radiance = ShadeReflectionHit(instance, primitive, query.CommittedTriangleBarycentrics(), hitPosition,
                                         direction, true, seed, hitObjectPositions);
#else
    float3 radiance = ShadeReflectionHit(instance, primitive, query.CommittedTriangleBarycentrics(), hitPosition,
                                         direction, true, seed);
#endif
    if (useWorld)
    {
        LumenWorldInsert(address, radiance, refresh);
    }
    return radiance;
}

float3 LumenIncoming(float3 position, float3 normal, uint seed, out float hitDistance)
{
    float3 direction = LumenCosineDirection(normal, seed);
    return LumenIncomingDirection(position, normal, direction, seed, hitDistance);
}

// 確率的なライト部分集合：各ライトを確率 M/N で候補へ加える（開始位置はランダム、
// 間隔は固定）。その後、重み付きリザーバーサンプリングで 1 候補を選ぶ。
// N/M 倍して不偏性を保ち、テクセルごとのコストをライト評価 32 回に制限する。
// これにより O(ライト数) を避ける（夜の街のシーンでは 2000 灯）。
static const uint LUMEN_LIGHT_CANDIDATES = 32;

float3 LumenDirect(float3 position, float3 normal, uint seed)
{
    uint lightCount = ReflectionExtent.w;
    if (lightCount == 0)
    {
        return 0;
    }
    uint candidates = min(lightCount, LUMEN_LIGHT_CANDIDATES);
    uint stride = max(lightCount / candidates, 1u);
    uint start = ReflectionHash(seed * 747796405u + 2891336453u) % lightCount;
    float3 incident = 0;
    float3 selectedDirection = 0;
    float sum = 0;
    float selectedWeight = 0;
    float selectedRange = 0;
    bool selectedShadow = false;
    float random = ((ReflectionHash(seed) >> 8) + 0.5f) / 16777216.0f;
    for (uint k = 0; k < candidates; ++k)
    {
        uint i = (start + k * stride) % lightCount;
        ReflectionLight light = ReflectionLights[i];
        if (light.Color.a <= 0.0f)
        {
            continue;
        }
        float3 direction;
        float attenuation, volume;
        ResolveSingleLightCommon(position, light.Direction, light.PositionType, light.Extras, direction, attenuation,
                                 volume);
        float cosine = saturate(dot(normal, direction));
        if (cosine <= 0.0f)
        {
            continue;
        }
        attenuation *= ReflectionLightTransmission(light.Flags.y, position, direction);
        float3 contribution = light.Color.rgb * light.Color.a * cosine * attenuation;
        float weight = dot(contribution, float3(0.2126f, 0.7152f, 0.0722f));
        if (weight <= 1e-7f)
        {
            continue;
        }
        sum += weight;
        float probability = weight / sum;
        if (random < probability)
        {
            random /= probability;
            incident = contribution;
            selectedWeight = weight;
            selectedDirection = direction;
            selectedRange = light.PositionType.w < 0.5f
                                ? SceneRayParameters.x
                                : min(length(light.PositionType.xyz - position), SceneRayParameters.x);
            selectedShadow = light.Flags.x != 0;
        }
        else
        {
            random = (random - probability) / max(1 - probability, 1e-6f);
        }
    }
    if (selectedWeight <= 0)
    {
        return 0;
    }
    float visibility = selectedShadow ? TraceBounceVisibility(position, normal, selectedDirection, selectedRange) : 1;
    return incident * (visibility * sum / selectedWeight * (float(lightCount) / float(candidates)));
}

[numthreads(8, 8, 1)] void LumenUpdateLighting(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= 16) || id.z >= LumenCounts.z * 6)
    {
        return;
    }
    uint4 work = LumenWork[LumenCounts.y + id.z / 6];
    uint2 texel = id.xy + uint2((id.z % 6) * 16, work.y * 16);
    float4 surface = LumenPosition[texel];
    if (surface.w == 0)
    {
        return;
    }
    float3 normal = LumenNormal[texel].xyz;
    uint seed = ReflectionHash(texel.x + texel.y * 96 + ReflectionExtent.z * 104729u);
    float distance;
    float3 indirect = 0;
    if (LumenSettings.w > 0.5f)
    {
        indirect = LumenIncoming(surface.xyz, normal, seed, distance) * 3.14159265f;
        if (GiParameters.w > 0.5f)
        {
            indirect += SampleEmissiveIrradiance(surface.xyz, normal, seed + 17, texel, false);
        }
    }
    float3 total = indirect + LumenDirect(surface.xyz, normal, seed ^ 0x5bd1e995u);
    float4 previous = LumenTotalRead[texel];
    float count = min(previous.w + 1, LumenSettings.x);
    float3 oldIndirect = LumenIndirectRead[texel].rgb;
    // 読み取り用と書き込み用のアトラスを分け、走査順序が反射光の解を変えないようにする。
    total = lerp(previous.rgb, min(max(total, 0), 4096), 1 / count);
    indirect = lerp(oldIndirect, min(max(indirect, 0), 4096), 1 / count);
    LumenTotalWrite[texel] = float4(total, count);
    LumenIndirectWrite[texel] = float4(indirect, count);
}

// 64 レーンのグループで 8 プローブ x 8 レイを処理する。以前の 8 レーングループではウェーブの大半が遊休だった。
// プローブの記録（LUMEN_PROBE_STRIDE 個の float4、LumenCounts.w の bit 0 でダブルバッファー化）：
// [0] プローブ法線での放射照度（rgb）、ヒット距離
// [1..3] 法線の傾きに対するチャンネルごとの放射照度勾配（xyz）、[1].w = 履歴の長さ
#define LUMEN_PROBES_PER_GROUP 8
#define LUMEN_PROBE_STRIDE 4
uint LumenProbeCount()
{
    return LumenGrid.x * LumenGrid.y;
}

uint LumenProbeBase(bool previous)
{
    return ((LumenCounts.w & 1u) ^ (previous ? 1u : 0u)) * LumenProbeCount();
}

groupshared float4 LumenProbeSamples[64];
groupshared float3 LumenProbeDirections[64];
groupshared float4 LumenProbeSharedPosition[LUMEN_PROBES_PER_GROUP];
groupshared float3 LumenProbeSharedNormal[LUMEN_PROBES_PER_GROUP];
groupshared float3 LumenProbeSharedMeshPosition[LUMEN_PROBES_PER_GROUP];

// プローブの面上の点を前フレームのグリッドへ再投影し、保存されたガイドと照合する。
bool LumenFindHistory(float3 position, float3 normal, out uint previousIndex)
{
    previousIndex = 0;
    if ((LumenCounts.w & 2u) == 0)
    {
        return false;
    }
    float4 clip = mul(float4(position, 1), AdaptivePreviousViewProjection);
    // 逆 Z の深度 0 は LumenTraceProbes で空として扱う。前フレームのクリップ範囲外も除外する。
    if (clip.w <= 1e-5f || clip.z <= 0.0f || clip.z > clip.w)
    {
        return false;
    }
    float2 ndc = clip.xy / clip.w;
    float2 pixel = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * ReflectionExtent.xy;
    if (any(pixel < 0) || any(pixel >= ReflectionExtent.xy))
    {
        return false;
    }
    // 再投影先は小数ピクセル。最後の短い区間も含め、実際のサンプル中心同士の中点で切り替える。
    float first = float(LumenGrid.z / 2u) + 0.5f;
    float2 lower = floor((pixel - first) / LumenGrid.z);
    float2 left = first + lower * LumenGrid.z;
    float2 right = min(left + LumenGrid.z, float2(ReflectionExtent.xy) - 0.5f);
    int2 nearest = int2(lower) + int2(pixel >= (left + right) * 0.5f);
    int2 probe = clamp(nearest, int2(0, 0), int2(LumenGrid.xy) - 1);
    previousIndex = probe.y * LumenGrid.x + probe.x;
    LumenProbe guide = LumenProbeGuide[LumenProbeBase(true) + previousIndex];
    if (guide.Position.w == 0 || dot(guide.Normal.xyz, normal) < 0.95f)
    {
        return false;
    }
    float3 delta = guide.Position.xyz - position;
    float tolerance = max(0.01f, guide.Normal.w * 0.01f);
    return abs(dot(delta, normal)) < tolerance && length(delta) < tolerance * 4 + LumenGrid.z * guide.Normal.w * 0.002f;
}

[numthreads(64, 1, 1)] void LumenTraceProbes(uint3 group : SV_GroupID, uint threadIndex : SV_GroupIndex)
{
    uint lane = threadIndex & 7;
    uint local = threadIndex >> 3;
    uint index = group.x * LUMEN_PROBES_PER_GROUP + local;
    bool valid = index < LumenProbeCount();
    uint2 probe = valid ? uint2(index % LumenGrid.x, index / LumenGrid.x) : 0;
    uint2 pixel = min(probe * LumenGrid.z + LumenGrid.z / 2, ReflectionExtent.xy - 1);
    uint current = LumenProbeBase(false);

    // プローブの GBuffer 読み取りとワールド座標復元は 8 レーン共通なので、lane 0 で 1 回だけ計算して共有する。
    if (lane == 0)
    {
        float depth = valid ? ReflectionDepth.Load(int3(pixel, 0)) : 0.0f;
        bool sky = !valid || depth <= 0.0f;
        float3 position = ReflectionCamera.xyz;
        float3 normal = float3(0, 1, 0);
        float3 meshPosition = position;
        if (!sky)
        {
            float2 uv = (pixel + 0.5f) / ReflectionExtent.xy;
            float4 world = mul(float4(uv.x * 2 - 1, 1 - uv.y * 2, depth, 1), ReflectionInvViewProjection);
            position = world.xyz / world.w;
            float4 normalSample = ReflectionNormal.Load(int3(pixel, 0));
            normal = normalize(normalSample.xyz * 2 - 1);
            meshPosition = ReflectionMeshPositionFromNormalAlpha(position, normal, normalSample.a);
        }
        LumenProbeSharedPosition[local] = float4(position, sky ? 0.0f : 1.0f);
        LumenProbeSharedNormal[local] = normal;
        LumenProbeSharedMeshPosition[local] = meshPosition;
        if (valid)
        {
            LumenProbe guide;
            guide.Position = float4(position, sky ? 0.0f : 1.0f);
            guide.Normal = float4(normal, sky ? 0.0f : length(position - ReflectionCamera.xyz));
            LumenProbeGuide[current + index] = guide;
        }
    }
    GroupMemoryBarrierWithGroupSync();

    float4 sharedPos = LumenProbeSharedPosition[local];
    bool sky = sharedPos.w == 0.0f;
    float3 position = sharedPos.xyz;
    float3 normal = LumenProbeSharedNormal[local];
    float3 meshPosition = LumenProbeSharedMeshPosition[local];

    float4 signal = 0;
    float3 direction = normal;
    if (valid && !sky)
    {
        uint seed = ReflectionHash(index * 8 + lane + ReflectionExtent.z * 104729u);
        float distance;
        direction = LumenCosineDirection(normal, seed);
        float3 irradiance = LumenIncomingDirection(meshPosition, normal, direction, seed, distance) * 3.14159265f;
        if (GiParameters.w > 0.5f)
        {
            irradiance += SampleEmissiveIrradiance(meshPosition, normal, seed + 17, pixel + uint2(lane, 0), false);
        }
        signal = float4(min(max(irradiance, 0), 65504), distance);
    }
    // バリアは一様な制御フローに置く（全 64 レーンが到達する）。
    LumenProbeSamples[threadIndex] = signal;
    LumenProbeDirections[threadIndex] = direction;
    GroupMemoryBarrierWithGroupSync();
    if (!valid || lane != 0)
    {
        return;
    }
    uint record = (current + index) * LUMEN_PROBE_STRIDE;
    if (sky)
    {
        [unroll] for (uint i = 0; i < LUMEN_PROBE_STRIDE; ++i)
        {
            LumenProbeSignal[record + i] = 0;
        }
        return;
    }
    float4 average = 0;
    float3 gradient[3] = {float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0)};
    [unroll] for (uint s = 0; s < 8; ++s)
    {
        average += LumenProbeSamples[threadIndex + s] * 0.125f;
    }
    [unroll] for (uint k = 0; k < 8; ++k)
    {
        // 平均を中心に、法線の傾きと放射照度の関係を線形近似する（コサインサンプルでは E[t t^T] = I/4）。
        // 1 フレーム 8 レイでは傾きのノイズが多いため、1/2 に減衰させる。
        float3 value = LumenProbeSamples[threadIndex + k].rgb - average.rgb;
        float3 d = LumenProbeDirections[threadIndex + k];
        float3 tangent = d - normal * dot(d, normal);
        gradient[0] += tangent * (value.r * 0.25f);
        gradient[1] += tangent * (value.g * 0.25f);
        gradient[2] += tangent * (value.b * 0.25f);
    }
    float history = 1;
    uint previous;
    if (LumenFindHistory(position, normal, previous))
    {
        uint old = (LumenProbeBase(true) + previous) * LUMEN_PROBE_STRIDE;
        float4 oldAverage = LumenProbeSignal[old];
        float oldCount = LumenProbeSignal[old + 1].w;
        float limit = min(LumenSettings.x, 8);
        history = min(oldCount + 1, limit);
        float alpha = 1 / history;
        // 履歴の輝度を新しいサンプルに対して制限し、照明変更後の残像を抑える。
        float newLuma = dot(average.rgb, float3(0.2126f, 0.7152f, 0.0722f));
        float oldLuma = dot(oldAverage.rgb, float3(0.2126f, 0.7152f, 0.0722f));
        float clampScale = oldLuma > newLuma * 4 + 1e-3f ? (newLuma * 4 + 1e-3f) / oldLuma : 1;
        average = lerp(oldAverage * float4(clampScale.xxx, 1), average, alpha);
        [unroll] for (uint c = 0; c < 3; ++c)
        {
            gradient[c] = lerp(LumenProbeSignal[old + 1 + c].xyz * clampScale, gradient[c], alpha);
        }
    }
    LumenProbeSignal[record] = average;
    LumenProbeSignal[record + 1] = float4(gradient[0], history);
    LumenProbeSignal[record + 2] = float4(gradient[1], 0);
    LumenProbeSignal[record + 3] = float4(gradient[2], 0);
}

float3 LumenEvaluateProbe(uint record, float3 base, float3 normal, float3 probeNormal)
{
    float3 tilt = normal - probeNormal;
    float3 delta = float3(dot(LumenProbeSignal[record + 1].xyz, tilt), dot(LumenProbeSignal[record + 2].xyz, tilt),
                          dot(LumenProbeSignal[record + 3].xyz, tilt));
    return max(base + delta, base * 0.25f);
}

// 両端は可視の G-buffer サンプルなので、再接続する区間はピクセルごとの TLAS レイではなく
// 深度バッファーで検査する。クリップ空間の線形補間でループ内の行列乗算を 6 回から 1 回へ削減する。
bool LumenProbeVisibleScreen(float4 clipOrigin, float3 target)
{
    float4 clipTarget = mul(float4(target, 1.0f), ReflectionViewProjection);
    [unroll] for (uint marchStep = 1; marchStep <= 6; ++marchStep)
    {
        float4 clip = lerp(clipOrigin, clipTarget, marchStep * (1.0f / 7.0f));
        if (clip.w <= 1e-5f)
        {
            return false;
        }
        float3 ndc = clip.xyz / clip.w;
        float2 screen = float2(ndc.x * 0.5f + 0.5f, 0.5f - ndc.y * 0.5f) * ReflectionExtent.xy;
        if (any(screen < 0) || any(screen >= ReflectionExtent.xy))
        {
            return false;
        }
        float scene = ReflectionDepth.Load(int3(screen, 0));
        if (scene > ndc.z + max(2e-5f, ndc.z * 0.02f))
        {
            return false;
        }
    }
    return true;
}

bool LumenProbeVisible(float3 origin, float4 clipOrigin, float3 probePosition, float3 probeNormal)
{
    float3 target = probePosition + probeNormal * SceneRayParameters.y;
    float3 delta = target - origin;
    float distSq = dot(delta, delta);
    float minDist = SceneRayParameters.y * 2.0f;
    if (distSq <= minDist * minDist)
    {
        return true;
    }
    if (LumenSettings.z < 0.5f)
    {
        return LumenProbeVisibleScreen(clipOrigin, target);
    }
    float dist = sqrt(distSq);
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = delta / dist;
    ray.TMin = SceneRayParameters.y * 0.25f;
    ray.TMax = dist - SceneRayParameters.y * 0.5f;
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    CountTelemetryRay(RAY_TELEMETRY_RADIANCE_SHADOW);
    query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
    while (query.Proceed())
    {
    }
    return query.CommittedStatus() == COMMITTED_NOTHING;
}

// LumenTraceProbes と同じ整数ピクセル中心を使う。最後のプローブを画面端に
// クランプした場合だけ、その直前の区間を実際のピクセル間隔で補間する。
float2 LumenProbeGridPosition(uint2 pixel, uint2 extent, uint2 count, uint spacing, out int2 base)
{
    float2 first = min(spacing / 2u, extent - 1u);
    float2 offset = float2(pixel) - first;
    // 区間の判定だけを半ピクセル内側に寄せ、整数境界での除算の丸め誤差を避ける。
    float2 lower = floor((offset + 0.5f) / spacing);
    float2 origin = lower * spacing;
    float2 remaining = float2(extent - 1u) - first - origin;
    // 最終区間は lower == count - 2。両端の外側では通常の間隔で重みを減衰させる。
    float2 span = select(lower + 2.0f == count, min(remaining, float(spacing)), float(spacing));
    base = int2(lower);
    return lower + (offset - origin) / span;
}

bool LumenGatherIrradiance(float3 position, float3 normal, uint2 pixel, out float3 irradiance, out float distance)
{
    irradiance = 0;
    distance = 0;
    if (LumenCounts.x == 0)
    {
        return false;
    }
    if (LumenSettings.y > 1.5f)
    {
        RayDesc ray;
        ray.Direction = normalize(position - ReflectionCamera.xyz);
        ray.Origin = ReflectionCamera.xyz;
        ray.TMin = 0;
        ray.TMax = length(position - ray.Origin) + 0.05f;
        RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(LightingScene, RAY_FLAG_NONE, 0x03, ray);
        while (query.Proceed())
        {
        }
        float3 total, indirect;
        bool covered = query.CommittedStatus() != COMMITTED_NOTHING &&
                       LumenLookup(query.CommittedInstanceID(), position, normal, total, indirect);
        irradiance = covered ? float3(0, 1, 0) : float3(1, 0, 1);
        return true;
    }
    int2 base;
    float2 gridPosition = LumenProbeGridPosition(pixel, ReflectionExtent.xy, LumenGrid.xy, LumenGrid.z, base);
    int2 nearest = clamp(int2(floor(gridPosition + 0.5f)), int2(0, 0), int2(LumenGrid.xy) - 1);
    bool singleProbe = LumenGrid.z >= 12u;
    uint probeBase = LumenProbeBase(false);
    float3 visibilityOrigin = position + normal * SceneRayParameters.y;
    float4 clipOrigin = 0;
    if (LumenSettings.z < 0.5f)
    {
        clipOrigin = mul(float4(visibilityOrigin, 1.0f), ReflectionViewProjection);
    }
    float totalWeight = 0;
    uint probeIterations = singleProbe ? 1u : 4u;
    for (uint i = 0; i < probeIterations; ++i)
    {
        int2 probe = singleProbe ? nearest : (base + int2(i & 1, i >> 1));
        // サンプル中心では重みがゼロの隣接ガイドを読まない。
        float2 weight2 = saturate(1 - abs(gridPosition - probe));
        float spatialWeight = weight2.x * weight2.y;
        if (any(probe < 0) || any(probe >= int2(LumenGrid.xy)) || spatialWeight == 0.0f)
        {
            continue;
        }
        uint index = probeBase + probe.y * LumenGrid.x + probe.x;
        LumenProbe guide = LumenProbeGuide[index];
        // 方向付きプローブで小さな法線変化を外挿し、曲面が完全な DXR GI 経路へ
        // フォールバックするのを防ぐ。重みは引き続き法線の一致を優先する。
        float normalAgreement = dot(normal, guide.Normal.xyz);
        if (guide.Position.w == 0 || normalAgreement < 0.9f)
        {
            continue;
        }
        float3 delta = guide.Position.xyz - position;
        float separation = abs(dot(delta, normal));
        // 短い再接続の可視性レイのコストを払う前に、無関係な平面を除外する。
        float planeTolerance = max(0.002f, length(delta) * 0.01f);
        if (separation > planeTolerance)
        {
            continue;
        }
        float weight = spatialWeight * saturate((normalAgreement - 0.9f) * 10);
        if (weight < 1e-5f)
        {
            continue;
        }
        if (!LumenProbeVisible(visibilityOrigin, clipOrigin, guide.Position.xyz, guide.Normal.xyz))
        {
            continue;
        }
        uint record = index * LUMEN_PROBE_STRIDE;
        float4 baseSignal = LumenProbeSignal[record];
        irradiance += LumenEvaluateProbe(record, baseSignal.rgb, normal, guide.Normal.xyz) * weight;
        distance += baseSignal.w * weight;
        totalWeight += weight;
    }
    if (totalWeight < 0.05f)
    {
        if (LumenSettings.y < 0.5f)
        {
            return false;
        }
        irradiance = float3(1, 0, 1);
        return true;
    }
    irradiance /= totalWeight;
    distance /= totalWeight;
    if (LumenSettings.y > 0.5f)
    {
        irradiance = float3(0, 1, 0);
    }
    return all(isfinite(irradiance));
}
