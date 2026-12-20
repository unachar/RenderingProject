#include "noise.hlsl"

// =============================================================================================
// PlanetChunkStream.hlsl
// Earth-scale GPU-driven procedural planet renderer inspired by 3merillon/mote,
// extended with rivers, oceans, terraced cliffs, strata, clumped boulders/scree,
// cliff crags, and biome-grounded procedural forests.
//
// Pipeline:
//   1. Reset         : Initializes indirect dispatch/draw arguments and telemetry.
//   2. SelectChunks  : Evaluates 22-level cube-sphere LOD with spherical horizon &
//                      frustum culling, toroidal chunk caching, and gen throttling.
//   3. Generate      : Evaluates 9x9 terrain + hydrology + biome samples per new chunk.
//   4. EmitInstances : Compacts natural clumped rocks, cliff crags, and grounded trees
//                      into indirect-instanced buffers (zero cost for empty/culled cells).
//   5. Graphics Pass : Draws Terrain, Ocean/Rivers, Rocks, Crags, and Trees to GBuffer.
// =============================================================================================

static const uint kGridCells = 8u;
static const uint kGridVerts = 9u;
static const uint kSamplesPerSlot = kGridVerts * kGridVerts; // 81
static const uint kSampleStrideBytes = 32u;                  // 2 x float4
static const uint kMetaStrideBytes = 32u;                    // key, flags, bounds, biome
static const uint kLayerSlots = 6u * 144u;                   // 6 faces x 12x12 toroidal window
static const uint kLevelCount = 22u;
static const uint kFinestLevel = kLevelCount - 1u;
static const uint kTreeMinLevel = 13u;
static const uint kCragMinLevel = 14u;
static const uint kRockMinLevel = 16u;
static const uint kMaxGenerationsPerFrame = 768u;

static const uint kMaxRockInstances = 65536u;
static const uint kMaxTreeInstances = 49152u;
static const uint kMaxCragInstances = 16384u;

static const uint kTerrainVerticesPerChunk = kGridCells * kGridCells * 6u; // 384
static const uint kRockVerticesPerInstance = 120u;                         // 40 tris (watertight 8x5)
static const uint kCragVerticesPerInstance = 120u;                         // 40 tris (watertight 8x5)
static const uint kTreeVerticesPerInstance = 120u;                         // 40 tris

static const uint kChunkFlagHasWater = 1u;
static const uint kChunkFlagHasSteep = 2u;
static const uint kChunkFlagHasForest = 4u;
static const uint kChunkFlagHasLand = 8u;

static const float kNoWaterHeight = -100000.0f;

cbuffer PlanetFrame : register(b0)
{
    row_major float4x4 viewProjection;
    float4 frustumPlanes[6];
    float3 focus;
    float altitudeMetric;
    float3 eyeFromFocus;
    float radius;
    float3 cameraUp;
    float horizonMaxAngle;
    float3 sunDirection;
    float metresPerUnit;
    float3 sunColor;
    float timeSeconds;
    uint slots;
    uint resetCache;
    uint seed;
    uint featureFlags;
    float riverStrength;
    float cliffStrength;
    float rockDensity;
    float forestDensity;
    float seaLevelOffset;
    float lodScale;
    float padding0;
    float padding1;
};

static const uint kFeatureWater = 1u;
static const uint kFeatureRocks = 2u;
static const uint kFeatureTrees = 4u;
static const uint kFeatureFreezeLod = 8u;

struct RockInstance
{
    float3 worldPos;
    float scale;
    float3 axisX;
    float roundness;
    float3 axisY;
    float tint;
    float3 axisZ;
    float mossiness;
};

struct TreeInstance
{
    float3 worldPos;
    float height;
    float3 upDir;
    float crownRadius;
    float3 sideDir;
    float species;
    float3 tint;
    float seedPhase;
};

struct CragInstance
{
    float3 worldPos;
    float scale;
    float3 normalDir;
    float overhang;
    float3 sideDir;
    float tint;
    float3 upDir;
    float strataOffset;
};

RWByteAddressBuffer pool : register(u0);
RWByteAddressBuffer args : register(u1);
RWStructuredBuffer<RockInstance> rockInstancesOut : register(u2);
RWStructuredBuffer<TreeInstance> treeInstancesOut : register(u3);
RWStructuredBuffer<CragInstance> cragInstancesOut : register(u4);

ByteAddressBuffer terrainPool : register(t0);
StructuredBuffer<RockInstance> rockInstancesIn : register(t1);
StructuredBuffer<TreeInstance> treeInstancesIn : register(t2);
StructuredBuffer<CragInstance> cragInstancesIn : register(t3);

// Pool memory layout (byte offsets):
//   [0 .. slots * 32)                              : ChunkMeta (32 bytes / slot)
//   [slots * 32 .. slots * 36)                     : DrawTerrainSlots (4 bytes / slot)
//   [slots * 36 .. slots * 40)                     : GenerateSlots    (4 bytes / slot)
//   [slots * 40 .. slots * 44)                     : DrawWaterSlots   (4 bytes / slot)
//   [slots * 44 .. slots * 48)                     : ScatterSlots     (4 bytes / slot)
//   [slots * 48 .. slots * (48 + 81 * 32))         : Vertex samples   (2592 bytes / slot)

uint MetaAddress(uint slot)
{
    return slot * kMetaStrideBytes;
}

uint DrawTerrainListAddress(uint index)
{
    return slots * 32u + index * 4u;
}

uint GenerateListAddress(uint index)
{
    return slots * 36u + index * 4u;
}

uint DrawWaterListAddress(uint index)
{
    return slots * 40u + index * 4u;
}

uint ScatterListAddress(uint index)
{
    return slots * 44u + index * 4u;
}

uint SampleAddress(uint slot, uint sampleIndex)
{
    return slots * 48u + (slot * kSamplesPerSlot + sampleIndex) * kSampleStrideBytes;
}

float3 CubePoint(uint face, float2 uv)
{
    float signAxis = 1.0f;
    if ((face & 1u) != 0u)
    {
        signAxis = -1.0f;
    }

    if (face < 2u)
    {
        return float3(signAxis, signAxis * uv.x, uv.y);
    }

    if (face < 4u)
    {
        return float3(uv.y, signAxis, signAxis * uv.x);
    }

    return float3(signAxis * uv.x, uv.y, signAxis);
}

float2 ProjectFocusToFace(uint face)
{
    float2 uv;
    if (face < 2u)
    {
        uv = focus.yz;
    }
    else if (face < 4u)
    {
        uv = focus.zx;
    }
    else
    {
        uv = focus.xy;
    }

    if ((face & 1u) != 0u)
    {
        uv.x = -uv.x;
    }

    return uv;
}

float CubeMetric(float3 delta)
{
    float maxDelta = max(delta.x, max(delta.y, delta.z));
    return max(altitudeMetric, maxDelta);
}

bool ShouldSplitTile(uint face, uint2 tile, float width)
{
    float3 center = CubePoint(face, (float2(tile) + 0.5f) * width - 1.0f);
    float3 halfSize = abs(CubePoint(face, float2(width, width) * 0.5f) - CubePoint(face, float2(0.0f, 0.0f)));
    float metric = CubeMetric(abs(center - focus) - halfSize);
    return metric < 2.0f * width;
}

// Camera-relative position on the planet sphere without catastrophic cancellation.
float3 SphereRelativePosition(float3 cubePos, float heightMetres)
{
    float3 deltaCube = cubePos - focus;
    float lenSample = length(cubePos);
    float lenFocus = length(focus);
    float radialDelta = dot(deltaCube, cubePos + focus) / max(lenSample + lenFocus, 1e-6f);
    float3 surfaceRelative = (deltaCube - focus * (radialDelta / max(lenFocus, 1e-6f))) * (radius / max(lenSample, 1e-6f));
    float heightScene = heightMetres / metresPerUnit;
    return surfaceRelative - eyeFromFocus + cubePos * (heightScene / max(lenSample, 1e-6f));
}

bool IsSphereVisibleInFrustum(float3 center, float boundingRadius)
{
    [unroll]
    for (uint planeIndex = 0u; planeIndex < 5u; ++planeIndex)
    {
        float signedDistance = dot(frustumPlanes[planeIndex].xyz, center) + frustumPlanes[planeIndex].w;
        if (signedDistance < -boundingRadius)
        {
            return false;
        }
    }

    return true;
}

float FractalNoise3D(float3 p, uint salt, float frequency, uint octaves, bool ridged)
{
    float sum = 0.0f;
    float norm = 0.0f;
    float amplitude = 1.0f;
    float weight = 1.0f;

    [loop]
    for (uint i = 0u; i < octaves; ++i)
    {
        float3 q = p * frequency;
        float n = TextureNoise::Perlin(q.x, q.y, q.z, TextureNoise::Hash((seed ^ salt) + i * 1013u), 0);
        if (ridged)
        {
            n = 1.0f - abs(n);
            n = n * n * weight;
            weight = saturate(n * 2.0f);
        }
        sum += amplitude * n;
        norm += amplitude;
        if (ridged)
        {
            amplitude *= 0.48f;
        }
        else
        {
            amplitude *= 0.5f;
        }
        frequency *= 2.04f;
    }

    if (ridged)
    {
        return saturate(sum / max(norm, 1e-6f));
    }

    return saturate(0.5f + 0.8f * sum / max(norm, 1e-6f));
}

struct TerrainSample
{
    float terrainHeight;
    float waterHeight;
    float riverMask;
    float aridMask;
    float forestMask;
    float mountainMask;
    float cliffMask;
};

// Shared planetary geology + hydrology + biome field (matches PlanetRelief::EvaluateDetailed).
TerrainSample EvaluatePlanetSurface(float3 unitDir, float3 cubePos)
{
    TerrainSample result;
    result.terrainHeight = 0.0f;
    result.waterHeight = kNoWaterHeight;
    result.riverMask = 0.0f;
    result.aridMask = 0.0f;
    result.forestMask = 0.0f;
    result.mountainMask = 0.0f;
    result.cliffMask = 0.0f;

    float3 warpOffset = float3(
        FractalNoise3D(unitDir, 0x240c1461u, 2.45f, 2u, false),
        FractalNoise3D(unitDir, 0x4565c185u, 2.45f, 2u, false),
        FractalNoise3D(unitDir, 0x9c35d023u, 2.45f, 2u, false));
    float3 warped = unitDir + 0.23f * (2.0f * warpOffset - 1.0f);

    const float seaThreshold = 0.525f;
    float continental = FractalNoise3D(warped, 0xf9157a13u, 1.35f, 4u, false);

    float latitudeBelt = (abs(unitDir.y) - 0.36f) / 0.24f;
    float aridNoise = FractalNoise3D(warped, 0x51a7c3d1u, 2.2f, 3u, false);
    float arid = smoothstep(0.46f, 0.78f, aridNoise + 0.24f * exp(-latitudeBelt * latitudeBelt));
    result.aridMask = arid;

    if (continental <= seaThreshold)
    {
        float depthRatio = (seaThreshold - continental) / seaThreshold;
        float shelf = -650.0f * smoothstep(0.0f, 0.22f, depthRatio);
        float basin = -4200.0f * smoothstep(0.14f, 0.85f, depthRatio);
        float seabedHeight = shelf + basin - 180.0f * depthRatio;

        // Subtle seabed ripples and reefs on shallow shelves.
        float3 reefCoord = cubePos * 16384.0f;
        float reefDetail = TextureNoise::Perlin(reefCoord.x, reefCoord.y, reefCoord.z, seed ^ 0x4931u, 0) * 6.0f;
        seabedHeight += reefDetail * (1.0f - smoothstep(0.0f, 0.25f, depthRatio));

        result.terrainHeight = seabedHeight;
        if (seabedHeight < seaLevelOffset)
        {
            result.waterHeight = seaLevelOffset;
        }
        return result;
    }

    float landRatio = (continental - seaThreshold) / (1.0f - seaThreshold);
    float rollingHills = FractalNoise3D(warped, 0x3b8e1107u, 6.2f, 3u, false);
    float height = 340.0f * pow(max(landRatio, 0.0f), 0.85f) + 220.0f * landRatio * rollingHills;

    float inlandMask = smoothstep(0.015f, 0.18f, landRatio);
    float province = FractalNoise3D(warped, 0x67619f75u, 4.2f, 3u, true);
    float mountainBelt = inlandMask * smoothstep(0.32f, 0.78f, province);
    result.mountainMask = mountainBelt;

    // Multi-scale mountain ranges & dramatic alpine peaks (matching mote steepness cascade):
    // 300 km ranges -> 35 km massifs -> 8 km alpine peaks -> 2 km sharp spurs -> 600 m local crags.
    float massifRidge = FractalNoise3D(warped, 0xb1c333b3u, 22.0f, 4u, true);
    float alpinePeaks = FractalNoise3D(warped, 0x71e49a2bu, 140.0f, 4u, true);
    float sharpSpurs = FractalNoise3D(warped, 0x4a29f113u, 680.0f, 4u, true);
    float localCrags = FractalNoise3D(warped, 0x8f63b721u, 2600.0f, 3u, true);

    if (mountainBelt > 0.0f)
    {
        float uplift = 1150.0f * mountainBelt * mountainBelt;
        float rangeHeight = 3200.0f * mountainBelt * (0.18f + 0.82f * massifRidge * massifRidge);
        float peakHeight = 1650.0f * mountainBelt * (0.20f + 0.80f * massifRidge) * (alpinePeaks * alpinePeaks);
        float spurHeight = 520.0f * mountainBelt * smoothstep(0.25f, 0.85f, alpinePeaks) * sharpSpurs;
        float cragHeight = 145.0f * mountainBelt * localCrags;
        height += uplift + rangeHeight + peakHeight + spurHeight + cragHeight;
    }

    // Foothills & rolling ridges across non-mountainous continents so terrain has real vertical relief everywhere.
    float hillMask = inlandMask * (1.0f - 0.5f * mountainBelt);
    float foothillWave = FractalNoise3D(warped, 0x19d5e247u, 110.0f, 3u, false);
    float localHillWave = FractalNoise3D(warped, 0x62b8c319u, 560.0f, 3u, false);
    height += hillMask * (320.0f * foothillWave + 135.0f * localHillWave + 55.0f * sharpSpurs);

    // Terraced escarpments, canyon walls, and dramatic cliff faces.
    float cliffRegion = FractalNoise3D(warped, 0x91d4f209u, 18.0f, 3u, false);
    float cliffMask = smoothstep(0.44f, 0.74f, cliffRegion) * smoothstep(35.0f, 2600.0f, height) *
                      (1.0f - 0.45f * smoothstep(3600.0f, 5600.0f, height));
    if (cliffMask > 0.0f && cliffStrength > 0.0f)
    {
        const float terraceStepMetres = 95.0f;
        float scaledStep = height / terraceStepMetres;
        float floorStep = floor(scaledStep);
        float fracStep = scaledStep - floorStep;
        float terraced = (floorStep + smoothstep(0.14f, 0.84f, fracStep)) * terraceStepMetres;
        height = lerp(height, terraced, 0.62f * cliffMask * cliffStrength);
    }
    result.cliffMask = cliffMask * cliffStrength;

    // Real-scale winding river valleys & mountain streams carved into moist land.
    float moisture = 1.0f - 0.82f * arid;
    float riverZone = smoothstep(6.0f, 65.0f, height - seaLevelOffset) *
                      (1.0f - smoothstep(1850.0f, 2900.0f, height)) * moisture;
    if (riverZone > 0.0f && riverStrength > 0.0f)
    {
        float majorChannel = abs(FractalNoise3D(warped, 0x2c4f8a91u, 120.0f, 4u, false) - 0.5f) * 2.0f;
        float tribChannel = abs(FractalNoise3D(warped, 0x6e1a3d57u, 460.0f, 3u, false) - 0.5f) * 2.0f;

        float majorWidth = 0.032f * riverStrength;
        float tribWidth = 0.022f * riverStrength;
        float majorRiver = (1.0f - smoothstep(0.0f, majorWidth, majorChannel)) * riverZone;
        float tribRiver = (1.0f - smoothstep(0.0f, tribWidth, tribChannel)) * riverZone * 0.80f;
        float riverMask = max(majorRiver, tribRiver);

        float majorValley = (1.0f - smoothstep(0.0f, majorWidth * 5.0f, majorChannel)) * riverZone;
        float tribValley = (1.0f - smoothstep(0.0f, tribWidth * 4.2f, tribChannel)) * riverZone * 0.70f;
        float valleyMask = max(majorValley, tribValley);

        float preCarveHeight = height;
        float valleyCarve = valleyMask * (24.0f + 0.20f * min(preCarveHeight, 1100.0f));
        float channelCarve = riverMask * (12.0f + 22.0f * majorRiver);
        float carvedHeight = preCarveHeight - valleyCarve - channelCarve;

        result.riverMask = riverMask;
        if (riverMask > 0.08f)
        {
            result.waterHeight = max(seaLevelOffset, preCarveHeight - valleyCarve - 2.6f * riverMask);
        }

        height = carvedHeight;
    }

    // Medium-to-fine scale natural ground undulations (suppressed inside river water surface).
    float wildness = lerp(0.55f, 1.55f, mountainBelt) * (1.0f - 0.85f * result.riverMask);
    float3 midCoord = cubePos * 16384.0f;
    float midDetail = TextureNoise::Perlin(midCoord.x, midCoord.y, midCoord.z, seed ^ 0x1047u, 0) * 18.0f;
    float3 fineCoord = cubePos * 131072.0f;
    float fineDetail = 0.0f;
    [unroll]
    for (uint octave = 0u; octave < 4u; ++octave)
    {
        float weight = 2.2f / float(1u << octave);
        fineDetail += TextureNoise::Perlin(fineCoord.x, fineCoord.y, fineCoord.z, seed + octave * 137u, 0) * weight;
        fineCoord *= 2.0f;
    }

    // Sedimentary rock ledges inspired by mote's field.wgsl: light hard rock strata protrude subtly.
    float strataLedge = 0.0f;
    if (cliffStrength > 0.0f && height > seaLevelOffset + 25.0f)
    {
        float strataFold = TextureNoise::Perlin(cubePos.x * 512.0f, cubePos.y * 512.0f, cubePos.z * 512.0f, seed ^ 0x7711u, 0) * 85.0f;
        float bedCoord = (height + strataFold) / 14.0f;
        strataLedge = sin(bedCoord * 6.2831853f) * 1.4f * cliffStrength * saturate(mountainBelt + result.cliffMask);
    }

    height += (midDetail + fineDetail) * wildness + strataLedge;

    if (height < seaLevelOffset)
    {
        result.waterHeight = seaLevelOffset;
    }

    float altitudeAboveSea = height - seaLevelOffset;
    float treeline = 2250.0f - 1100.0f * smoothstep(0.55f, 0.92f, abs(unitDir.y));
    float forestHeightMask = smoothstep(10.0f, 55.0f, altitudeAboveSea) *
                             (1.0f - smoothstep(treeline - 450.0f, treeline, altitudeAboveSea));
    float groveNoise = FractalNoise3D(unitDir, 0x3391e41bu, 28.0f, 3u, false);
    float groveMask = smoothstep(0.32f, 0.68f, groveNoise + 0.25f * result.riverMask);
    result.forestMask = saturate(forestHeightMask * (1.0f - 0.85f * arid) * groveMask * (1.0f - smoothstep(0.15f, 0.55f, result.riverMask)));
    result.terrainHeight = clamp(height, -6400.0f, 8200.0f);
    return result;
}

// =============================================================================================
// Pass 1: Reset indirect arguments and frame telemetry
// =============================================================================================
[numthreads(1, 1, 1)]
void Reset(uint3 id : SV_DispatchThreadID)
{
    // 0:   GenerateDispatchArgs (x, y, z) + retiredCount
    args.Store4(0u, uint4(0u, 1u, 1u, 0u));
    // 16:  TerrainDrawArgs (VertexCountPerInstance, InstanceCount, StartVertex, StartInstance)
    args.Store4(16u, uint4(kTerrainVerticesPerChunk, 0u, 0u, 0u));
    // 32:  WaterDrawArgs
    args.Store4(32u, uint4(kTerrainVerticesPerChunk, 0u, 0u, 0u));
    // 48:  ScatterDispatchArgs (x, y, z) + culledChunks
    args.Store4(48u, uint4(0u, 1u, 1u, 0u));
    // 64:  RockDrawArgs
    args.Store4(64u, uint4(kRockVerticesPerInstance, 0u, 0u, 0u));
    // 80:  TreeDrawArgs
    args.Store4(80u, uint4(kTreeVerticesPerInstance, 0u, 0u, 0u));
    // 96:  CragDrawArgs
    args.Store4(96u, uint4(kCragVerticesPerInstance, 0u, 0u, 0u));
    // 112: Telemetry (genThrottled, totalActive, waterVisible, reserved)
    args.Store4(112u, uint4(0u, 0u, 0u, 0u));
}

// =============================================================================================
// Pass 2: GPU-Driven LOD Selection, Horizon Culling, Frustum Culling, & Cache Management
// =============================================================================================
[numthreads(12, 12, 1)]
void SelectChunks(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint face = group.z % 6u;
    uint level = group.z / 6u;
    uint count = 4u << level;
    float width = 2.0f / float(count);

    int2 start = clamp(int2(floor((ProjectFocusToFace(face) + 1.0f) / width)) - 6, 0, max(0, int(count) - 12));
    uint2 tile = uint2(start) + local.xy;
    uint slot = group.z * 144u + (tile.y % 12u) * 12u + (tile.x % 12u);

    bool inBounds = all(tile < count);
    bool parentSplit = (level == 0u) || ShouldSplitTile(face, tile >> 1u, width * 2.0f);
    bool selfSplit = (level + 1u < kLevelCount) && ShouldSplitTile(face, tile, width);
    bool active = inBounds && parentSplit && !selfSplit;

    uint4 oldMeta = uint4(0u, 0u, 0u, 0u);
    if (resetCache == 0u)
    {
        oldMeta = pool.Load4(MetaAddress(slot));
    }

    uint2 oldKey = oldMeta.xy;
    uint2 newKey = tile + 1u;

    if ((featureFlags & kFeatureFreezeLod) != 0u && resetCache == 0u)
    {
        active = (oldKey.x != 0u);
        if (active)
        {
            newKey = oldKey;
            tile = oldKey - 1u;
        }
    }

    if (oldKey.x != 0u && (!active || any(newKey != oldKey)))
    {
        args.InterlockedAdd(12u, 1u);
    }

    if (!active)
    {
        if (oldKey.x != 0u || resetCache != 0u)
        {
            pool.Store4(MetaAddress(slot), uint4(0u, 0u, 0u, 0u));
        }
        return;
    }

    args.InterlockedAdd(116u, 1u);

    // Spherical horizon culling & view-frustum culling using chunk bounding sphere.
    float3 cubeCenter = CubePoint(face, (float2(tile) + 0.5f) * width - 1.0f);
    float3 unitCenter = normalize(cubeCenter);
    float angularHalfDiagonal = width * 0.92f;
    float centerAngle = acos(clamp(dot(unitCenter, cameraUp), -1.0f, 1.0f));
    bool behindHorizon = (level >= 1u) && (centerAngle > horizonMaxAngle + angularHalfDiagonal);

    float chordHalfMetres = (radius * metresPerUnit) * width * 0.85f;
    float radialMarginMetres = 9500.0f;
    if (level >= 8u && all(oldKey == newKey))
    {
        float4 bounds = asfloat(pool.Load4(MetaAddress(slot) + 16u));
        float midHeight = 0.5f * (bounds.x + bounds.y);
        float halfHeight = 0.5f * max(bounds.y - bounds.x, 120.0f) + 60.0f;
        float3 sphereCenter = SphereRelativePosition(cubeCenter, midHeight);
        float sphereRadius = (chordHalfMetres + halfHeight) / metresPerUnit;
        if (behindHorizon || !IsSphereVisibleInFrustum(sphereCenter, sphereRadius))
        {
            args.InterlockedAdd(60u, 1u);
            return;
        }
    }
    else
    {
        float3 sphereCenter = SphereRelativePosition(cubeCenter, 1200.0f);
        float sphereRadius = (chordHalfMetres + radialMarginMetres) / metresPerUnit;
        if (behindHorizon || !IsSphereVisibleInFrustum(sphereCenter, sphereRadius))
        {
            args.InterlockedAdd(60u, 1u);
            return;
        }
    }

    bool needsGenerate = any(oldKey != newKey);
    if (needsGenerate)
    {
        uint genIndex;
        args.InterlockedAdd(0u, 1u, genIndex);
        if (genIndex >= kMaxGenerationsPerFrame)
        {
            // Keep dispatch count clamped; retry on the next frame without drawing uninitialized data.
            args.InterlockedAdd(112u, 1u);
            return;
        }

        pool.Store4(MetaAddress(slot), uint4(newKey.x, newKey.y, kChunkFlagHasLand | kChunkFlagHasWater, 0u));
        pool.Store(GenerateListAddress(genIndex), slot);
    }

    uint terrainDrawIndex;
    args.InterlockedAdd(20u, 1u, terrainDrawIndex);
    pool.Store(DrawTerrainListAddress(terrainDrawIndex), slot);

    uint chunkFlags = oldMeta.z;
    if (needsGenerate)
    {
        chunkFlags = kChunkFlagHasWater | kChunkFlagHasLand;
    }

    if ((featureFlags & kFeatureWater) != 0u && (chunkFlags & kChunkFlagHasWater) != 0u)
    {
        uint waterDrawIndex;
        args.InterlockedAdd(36u, 1u, waterDrawIndex);
        pool.Store(DrawWaterListAddress(waterDrawIndex), slot);
        args.InterlockedAdd(120u, 1u);
    }

    bool wantsScatter = ((featureFlags & (kFeatureRocks | kFeatureTrees)) != 0u) && (level >= kTreeMinLevel);
    if (wantsScatter)
    {
        uint scatterIndex;
        args.InterlockedAdd(48u, 1u, scatterIndex);
        pool.Store(ScatterListAddress(scatterIndex), slot);
    }
}

// =============================================================================================
// Pass 3: Generate 9x9 Terrain + Hydrology + Biome Samples for Newly Streamed Chunks
// =============================================================================================
groupshared uint g_GroupFlags;
groupshared int g_MinHeightMillimetres;
groupshared int g_MaxHeightMillimetres;

[numthreads(9, 9, 1)]
void Generate(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex == 0u)
    {
        g_GroupFlags = 0u;
        g_MinHeightMillimetres = 20000000;
        g_MaxHeightMillimetres = -20000000;
    }
    GroupMemoryBarrierWithGroupSync();

    if (group.x >= kMaxGenerationsPerFrame)
    {
        return;
    }

    uint slot = pool.Load(GenerateListAddress(group.x));
    uint2 tile = pool.Load2(MetaAddress(slot)) - 1u;
    uint layer = slot / 144u;
    uint face = layer % 6u;
    uint level = layer / 6u;

    int extent = int(16u << level); // 4 tiles * 8 cells / 2 = 16 at level 0
    int2 lattice = int2(tile * kGridCells + local.xy) - extent;
    float3 cubePos = CubePoint(face, float2(lattice) / float(extent));
    float3 unitDir = normalize(cubePos);

    TerrainSample surface = EvaluatePlanetSurface(unitDir, cubePos);
    uint sampleIndex = local.y * kGridVerts + local.x;
    uint address = SampleAddress(slot, sampleIndex);

    pool.Store4(address, asuint(float4(cubePos, surface.terrainHeight)));
    pool.Store4(address + 16u, asuint(float4(surface.waterHeight, surface.riverMask, surface.aridMask, surface.forestMask)));

    uint localFlags = 0u;
    if (surface.waterHeight > kNoWaterHeight * 0.5f)
    {
        localFlags |= kChunkFlagHasWater;
    }
    if (surface.terrainHeight >= seaLevelOffset - 2.0f)
    {
        localFlags |= kChunkFlagHasLand;
    }
    if (surface.forestMask > 0.08f)
    {
        localFlags |= kChunkFlagHasForest;
    }
    if (surface.cliffMask > 0.15f || surface.mountainMask > 0.25f)
    {
        localFlags |= kChunkFlagHasSteep;
    }

    InterlockedOr(g_GroupFlags, localFlags);
    float topHeight = surface.terrainHeight;
    if (surface.waterHeight > topHeight)
    {
        topHeight = surface.waterHeight;
    }
    InterlockedMin(g_MinHeightMillimetres, int(surface.terrainHeight * 100.0f));
    InterlockedMax(g_MaxHeightMillimetres, int(topHeight * 100.0f));
    GroupMemoryBarrierWithGroupSync();

    if (groupIndex == 0u)
    {
        uint2 storedKey = pool.Load2(MetaAddress(slot));
        pool.Store4(MetaAddress(slot), uint4(storedKey.x, storedKey.y, g_GroupFlags, 0u));
        float minHeight = float(g_MinHeightMillimetres) * 0.01f;
        float maxHeight = float(g_MaxHeightMillimetres) * 0.01f;
        pool.Store4(MetaAddress(slot) + 16u, asuint(float4(minHeight, maxHeight, surface.mountainMask, surface.cliffMask)));
    }
}

// =============================================================================================
// Shared Ground Geomorph Evaluation (used by Terrain, Water, and Instance Grounding)
// =============================================================================================
struct GroundSampleData
{
    float3 worldPos;
    float terrainHeight;
    float waterHeight;
    float riverMask;
    float aridMask;
    float forestMask;
    float3 cubePos;
};

GroundSampleData LoadGroundVertexFromBuffer(ByteAddressBuffer buffer, uint slot, uint2 grid)
{
    uint level = slot / kLayerSlots;
    uint sampleIndex = grid.y * kGridVerts + grid.x;
    uint address = SampleAddress(slot, sampleIndex);

    float4 s0 = asfloat(buffer.Load4(address));
    float4 s1 = asfloat(buffer.Load4(address + 16u));

    GroundSampleData result;
    result.cubePos = s0.xyz;
    result.terrainHeight = s0.w;
    result.waterHeight = s1.x;
    result.riverMask = s1.y;
    result.aridMask = s1.z;
    result.forestMask = s1.w;
    result.worldPos = SphereRelativePosition(s0.xyz, s0.w);

    uint offsetSamples = (grid.x & 1u) + kGridVerts * (grid.y & 1u);
    if (level > 0u && offsetSamples != 0u)
    {
        uint offsetBytes = offsetSamples * kSampleStrideBytes;
        float4 a0 = asfloat(buffer.Load4(address - offsetBytes));
        float4 b0 = asfloat(buffer.Load4(address + offsetBytes));
        float3 posA = SphereRelativePosition(a0.xyz, a0.w);
        float3 posB = SphereRelativePosition(b0.xyz, b0.w);
        float width = 2.0f / float(4u << level);
        float blend = smoothstep(3.0f, 4.0f, CubeMetric(abs(s0.xyz - focus)) / width);

        result.worldPos = lerp(result.worldPos, 0.5f * (posA + posB), blend);
        result.terrainHeight = lerp(result.terrainHeight, 0.5f * (a0.w + b0.w), blend);
    }

    return result;
}

GroundSampleData LoadGroundVertexRW(uint slot, uint2 grid)
{
    uint level = slot / kLayerSlots;
    uint sampleIndex = grid.y * kGridVerts + grid.x;
    uint address = SampleAddress(slot, sampleIndex);

    float4 s0 = asfloat(pool.Load4(address));
    float4 s1 = asfloat(pool.Load4(address + 16u));

    GroundSampleData result;
    result.cubePos = s0.xyz;
    result.terrainHeight = s0.w;
    result.waterHeight = s1.x;
    result.riverMask = s1.y;
    result.aridMask = s1.z;
    result.forestMask = s1.w;
    result.worldPos = SphereRelativePosition(s0.xyz, s0.w);

    uint offsetSamples = (grid.x & 1u) + kGridVerts * (grid.y & 1u);
    if (level > 0u && offsetSamples != 0u)
    {
        uint offsetBytes = offsetSamples * kSampleStrideBytes;
        float4 a0 = asfloat(pool.Load4(address - offsetBytes));
        float4 b0 = asfloat(pool.Load4(address + offsetBytes));
        float3 posA = SphereRelativePosition(a0.xyz, a0.w);
        float3 posB = SphereRelativePosition(b0.xyz, b0.w);
        float width = 2.0f / float(4u << level);
        float blend = smoothstep(3.0f, 4.0f, CubeMetric(abs(s0.xyz - focus)) / width);

        result.worldPos = lerp(result.worldPos, 0.5f * (posA + posB), blend);
        result.terrainHeight = lerp(result.terrainHeight, 0.5f * (a0.w + b0.w), blend);
    }

    return result;
}

void EvaluateCellSurface(uint slot, uint2 cell, float2 uv,
                         out float3 outPos, out float3 outNormal, out float3 outUp,
                         out float outHeight, out float outWaterHeight,
                         out float outRiver, out float outArid, out float outForest, out float3 outCube)
{
    GroundSampleData v00 = LoadGroundVertexRW(slot, cell);
    GroundSampleData v11 = LoadGroundVertexRW(slot, cell + uint2(1u, 1u));
    uint2 thirdOffset = uint2(0u, 1u);
    if (uv.x > uv.y)
    {
        thirdOffset = uint2(1u, 0u);
    }
    GroundSampleData vThird = LoadGroundVertexRW(slot, cell + thirdOffset);

    float wDiag = min(uv.x, uv.y);
    float wThird = abs(uv.x - uv.y);
    float w00 = 1.0f - wDiag - wThird;

    outPos = v00.worldPos * w00 + v11.worldPos * wDiag + vThird.worldPos * wThird;
    outHeight = v00.terrainHeight * w00 + v11.terrainHeight * wDiag + vThird.terrainHeight * wThird;
    outWaterHeight = max(v00.waterHeight, max(v11.waterHeight, vThird.waterHeight));
    outRiver = v00.riverMask * w00 + v11.riverMask * wDiag + vThird.riverMask * wThird;
    outArid = v00.aridMask * w00 + v11.aridMask * wDiag + vThird.aridMask * wThird;
    outForest = v00.forestMask * w00 + v11.forestMask * wDiag + vThird.forestMask * wThird;
    outCube = v00.cubePos * w00 + v11.cubePos * wDiag + vThird.cubePos * wThird;

    outUp = normalize(outPos + eyeFromFocus + normalize(focus) * radius);

    float3 edgeA = v11.worldPos - v00.worldPos;
    float3 edgeB = vThird.worldPos - v00.worldPos;
    float3 rawNormal = cross(edgeA, edgeB);
    float normalLen = length(rawNormal);
    if (normalLen > 1e-8f)
    {
        outNormal = rawNormal / normalLen;
        if (dot(outNormal, outUp) < 0.0f)
        {
            outNormal = -outNormal;
        }
    }
    else
    {
        outNormal = outUp;
    }
}

void BuildTangentBasis(float3 normal, out float3 outTangent, out float3 outBitangent)
{
    float3 refAxis = float3(0.0f, 1.0f, 0.0f);
    if (abs(normal.y) > 0.9f)
    {
        refAxis = float3(1.0f, 0.0f, 0.0f);
    }
    outTangent = normalize(cross(refAxis, normal));
    outBitangent = cross(normal, outTangent);
}

// =============================================================================================
// Pass 4: GPU-Compacted Procedural Instance Emission (Clumped Rocks, Cliff Crags, Grounded Trees)
// =============================================================================================
[numthreads(8, 8, 1)]
void EmitInstances(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint slot = pool.Load(ScatterListAddress(group.x));
    uint4 meta = pool.Load4(MetaAddress(slot));
    if (meta.x == 0u)
    {
        return;
    }

    uint2 tile = meta.xy - 1u;
    uint layer = slot / 144u;
    uint face = layer % 6u;
    uint level = layer / 6u;
    uint2 cell = local.xy;

    uint2 globalCell = tile * kGridCells + cell;
    uint cellHash = TextureNoise::Hash3(int3(globalCell, int(face * 31u + level)), seed ^ 0xa2bd4531u);
    float rand0 = TextureNoise::Unit(cellHash);
    float rand1 = TextureNoise::Unit(TextureNoise::Hash(cellHash + 17u));
    float rand2 = TextureNoise::Unit(TextureNoise::Hash(cellHash + 53u));
    float rand3 = TextureNoise::Unit(TextureNoise::Hash(cellHash + 97u));
    float rand4 = TextureNoise::Unit(TextureNoise::Hash(cellHash + 151u));
    float rand5 = TextureNoise::Unit(TextureNoise::Hash(cellHash + 223u));

    // Organic jitter inside cell (never centered on a uniform grid).
    float2 jitterUv = float2(0.08f + 0.84f * rand0, 0.08f + 0.84f * rand1);

    float3 pos;
    float3 normal;
    float3 up;
    float height;
    float waterHeight;
    float riverMask;
    float aridMask;
    float forestMask;
    float3 cubePos;
    EvaluateCellSurface(slot, cell, jitterUv, pos, normal, up, height, waterHeight, riverMask, aridMask, forestMask, cubePos);

    float slopeDot = dot(normal, up);
    float altitudeAboveSea = height - seaLevelOffset;
    float distanceMetres = length(pos) * metresPerUnit;
    bool isSubmergedOcean = (altitudeAboveSea < 0.4f);
    bool isInRiverChannel = (riverMask > 0.32f && waterHeight > height + 0.25f);

    float width = 2.0f / float(4u << level);
    float cellSizeMetres = (radius * metresPerUnit * width) / float(kGridCells);

    // -----------------------------------------------------------------------------------------
    // 1. Natural Clumped Boulders, Rocks, River Cobbles & Pebbles (mote stone_patch + stone_share)
    // -----------------------------------------------------------------------------------------
    if ((featureFlags & kFeatureRocks) != 0u && rockDensity > 0.0f && level >= kRockMinLevel && !isSubmergedOcean)
    {
        // Multi-scale organic clustering: creates boulder fields, clear meadows, and scree aprons.
        float3 patchCoordA = cubePos * 16384.0f;
        float3 patchCoordB = cubePos * 65536.0f;
        float patchA = TextureNoise::Perlin(patchCoordA.x, patchCoordA.y, patchCoordA.z, seed ^ 0x4119u, 0);
        float patchB = TextureNoise::Perlin(patchCoordB.x, patchCoordB.y, patchCoordB.z, seed ^ 0x8293u, 0);
        float clumpMask = smoothstep(-0.08f, 0.48f, patchA + 0.55f * patchB);

        // Biome & geomorphology probability modulation (talus at cliff feet, cobbles on riverbanks).
        float riverbankBoost = smoothstep(0.05f, 0.28f, riverMask) * (1.0f - smoothstep(0.32f, 0.60f, riverMask));
        float screeBoost = smoothstep(0.92f, 0.62f, slopeDot) * smoothstep(0.45f, 0.68f, slopeDot);
        float alpineBoost = smoothstep(900.0f, 2400.0f, altitudeAboveSea);
        float snowSuppression = smoothstep(2750.0f, 3800.0f, altitudeAboveSea);

        float biomeRate = 0.065f + 0.34f * clumpMask + 0.28f * screeBoost + 0.32f * riverbankBoost + 0.16f * alpineBoost;
        biomeRate *= (1.0f - 0.62f * snowSuppression);
        biomeRate *= (1.0f - 0.35f * forestMask);
        biomeRate *= rockDensity;

        // Avoid floating on near-vertical cliffs (crags handle vertical walls).
        bool validRockSlope = (slopeDot > 0.52f) && !isInRiverChannel;
        if (validRockSlope && rand2 < saturate(biomeRate))
        {
            float distanceFade = 1.0f - smoothstep(cellSizeMetres * 26.0f, cellSizeMetres * 44.0f, distanceMetres);
            if (distanceFade > 0.02f)
            {
                // Power-law size distribution (many small stones, occasional massive boulders).
                float powerSize = rand3 * rand4;
                float sizeMetres = lerp(0.16f, 2.85f, powerSize) * clamp(cellSizeMetres * 0.48f, 0.25f, 2.6f);
                if (riverbankBoost > 0.35f)
                {
                    sizeMetres *= 0.65f;
                }
                sizeMetres *= distanceFade;

                if (sizeMetres >= 0.05f)
                {
                    uint rockIndex;
                    args.InterlockedAdd(68u, 1u, rockIndex);
                    if (rockIndex < kMaxRockInstances)
                    {
                        float3 rockUp = normalize(lerp(up, normal, 0.65f));
                        float3 tangent;
                        float3 bitangent;
                        BuildTangentBasis(rockUp, tangent, bitangent);

                        float yaw = rand5 * 6.2831853f;
                        float sinYaw;
                        float cosYaw;
                        sincos(yaw, sinYaw, cosYaw);
                        float3 axisX = tangent * cosYaw + bitangent * sinYaw;
                        float3 axisZ = cross(rockUp, axisX);

                        // Natural rock proportions (flatter river cobbles, taller angular boulders).
                        float flatFactor = lerp(0.45f, 0.88f, TextureNoise::Unit(TextureNoise::Hash(cellHash + 307u)));
                        if (riverbankBoost > 0.3f)
                        {
                            flatFactor *= 0.72f;
                        }
                        float widthFactor = lerp(0.68f, 1.15f, TextureNoise::Unit(TextureNoise::Hash(cellHash + 409u)));

                        float scaleScene = sizeMetres / metresPerUnit;
                        // Firmly embed bottom into slope so bottoms never float.
                        float sinkMetres = sizeMetres * flatFactor * lerp(0.24f, 0.42f, 1.0f - slopeDot);
                        float3 groundedPos = pos - rockUp * (sinkMetres / metresPerUnit);

                        RockInstance rock;
                        rock.worldPos = groundedPos;
                        rock.scale = scaleScene;
                        rock.axisX = axisX * widthFactor;
                        rock.roundness = lerp(0.25f, 0.92f, max(riverbankBoost, TextureNoise::Unit(TextureNoise::Hash(cellHash + 521u)) * 0.6f));
                        rock.axisY = rockUp * flatFactor;
                        rock.tint = TextureNoise::Unit(TextureNoise::Hash(cellHash + 613u));
                        rock.axisZ = axisZ;
                        rock.mossiness = saturate((1.0f - aridMask) * (1.0f - snowSuppression) * (0.35f + 0.65f * forestMask));
                        rockInstancesOut[rockIndex] = rock;

                        // Companion satellite stone around larger boulders for natural talus clustering.
                        if (sizeMetres > 0.55f && rand5 > 0.38f)
                        {
                            uint satIndex;
                            args.InterlockedAdd(68u, 1u, satIndex);
                            if (satIndex < kMaxRockInstances)
                            {
                                float2 satUv = saturate(jitterUv + float2(cosYaw, sinYaw) * 0.28f);
                                float3 satPos;
                                float3 satNormal;
                                float3 satUp;
                                float satHeight;
                                float satWater;
                                float satRiver;
                                float satArid;
                                float satForest;
                                float3 satCube;
                                EvaluateCellSurface(slot, cell, satUv, satPos, satNormal, satUp, satHeight, satWater,
                                                    satRiver, satArid, satForest, satCube);

                                float satSize = sizeMetres * lerp(0.26f, 0.52f, rand4);
                                float satScaleScene = satSize / metresPerUnit;
                                float3 satRockUp = normalize(lerp(satUp, satNormal, 0.7f));
                                RockInstance sat;
                                sat.worldPos = satPos - satRockUp * ((satSize * 0.22f) / metresPerUnit);
                                sat.scale = satScaleScene;
                                sat.axisX = axisZ * 0.92f;
                                sat.roundness = rock.roundness;
                                sat.axisY = satRockUp * 0.58f;
                                sat.tint = frac(rock.tint + 0.37f);
                                sat.axisZ = -axisX;
                                sat.mossiness = rock.mossiness;
                                rockInstancesOut[satIndex] = sat;
                            }
                        }
                    }
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------
    // 2. Stratified Cliff Crags & Overhangs on Steep Escarpments (inspired by mote overhang.jpg)
    // -----------------------------------------------------------------------------------------
    if ((featureFlags & kFeatureRocks) != 0u && rockDensity > 0.0f &&
        level >= kCragMinLevel && level <= 19u && !isSubmergedOcean)
    {
        bool isCliffWall = (slopeDot < 0.78f && slopeDot > 0.18f && altitudeAboveSea > 35.0f);
        if (isCliffWall)
        {
            float3 cragCoord = cubePos * 8192.0f;
            float cragCluster = TextureNoise::Perlin(cragCoord.x, cragCoord.y, cragCoord.z, seed ^ 0x9931u, 0);
            float cragProb = smoothstep(0.05f, 0.55f, cragCluster) * smoothstep(0.78f, 0.52f, slopeDot) * 0.22f * rockDensity;

            if (rand3 < saturate(cragProb))
            {
                float cragFade = 1.0f - smoothstep(cellSizeMetres * 22.0f, cellSizeMetres * 40.0f, distanceMetres);
                float cragSizeMetres = clamp(cellSizeMetres * lerp(0.55f, 1.35f, rand4), 1.8f, 22.0f) * cragFade;
                if (cragSizeMetres >= 0.6f)
                {
                    uint cragIndex;
                    args.InterlockedAdd(100u, 1u, cragIndex);
                    if (cragIndex < kMaxCragInstances)
                    {
                        float3 outDir = normalize(normal - up * (dot(normal, up) * 0.35f));
                        float3 sideDir = normalize(cross(up, outDir));
                        float3 cragUp = cross(outDir, sideDir);

                        CragInstance crag;
                        // Anchor deep inside the cliff face so overhangs stay seamlessly rooted.
                        crag.worldPos = pos - outDir * ((cragSizeMetres * 0.38f) / metresPerUnit);
                        crag.scale = cragSizeMetres / metresPerUnit;
                        crag.normalDir = outDir;
                        crag.overhang = lerp(0.35f, 0.95f, rand5);
                        crag.sideDir = sideDir;
                        crag.tint = rand2;
                        crag.upDir = cragUp;
                        crag.strataOffset = height;
                        cragInstancesOut[cragIndex] = crag;
                    }
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------
    // 3. Biome-Grounded Procedural Trees & Forests (Conifers & Broadleaf Woodlands)
    // -----------------------------------------------------------------------------------------
    if ((featureFlags & kFeatureTrees) != 0u && forestDensity > 0.0f &&
        level >= kTreeMinLevel && level <= 19u && !isSubmergedOcean && !isInRiverChannel)
    {
        bool validTreeGround = (slopeDot > 0.68f) && (altitudeAboveSea > 10.0f) && (forestMask > 0.08f);
        if (validTreeGround)
        {
            // Natural woodland groves + lush gallery forests lining river valleys.
            float3 treeClusterCoord = cubePos * 32768.0f;
            float treePatch = TextureNoise::Perlin(treeClusterCoord.x, treeClusterCoord.y, treeClusterCoord.z, seed ^ 0x5521u, 0);
            float riverGallery = smoothstep(0.03f, 0.20f, riverMask) * (1.0f - smoothstep(0.24f, 0.35f, riverMask));
            float densityScale = clamp(cellSizeMetres / 9.0f, 0.35f, 1.35f);
            float treeProb = saturate((forestMask * 0.42f + riverGallery * 0.25f) * smoothstep(-0.25f, 0.45f, treePatch) * forestDensity * densityScale);

            if (rand4 < treeProb)
            {
                float maxTreeDistMetres = 5500.0f;
                float treeFade = 1.0f - smoothstep(maxTreeDistMetres * 0.65f, maxTreeDistMetres, distanceMetres);
                if (treeFade > 0.05f)
                {
                    uint treeIndex;
                    args.InterlockedAdd(84u, 1u, treeIndex);
                    if (treeIndex < kMaxTreeInstances)
                    {
                        float latitude = abs(normalize(cubePos).y);
                        float coniferTendency = smoothstep(550.0f, 1450.0f, altitudeAboveSea) +
                                                smoothstep(0.45f, 0.72f, latitude) * 0.85f;
                        float species = 0.0f; // 0 = broadleaf, 1 = conifer
                        if (rand5 < saturate(coniferTendency + 0.15f))
                        {
                            species = 1.0f;
                        }

                        float treeHeightMetres = lerp(8.5f, 22.0f, rand3) * lerp(1.0f, 0.65f, smoothstep(1400.0f, 2200.0f, altitudeAboveSea));
                        treeHeightMetres *= treeFade;
                        float crownMetres = treeHeightMetres * lerp(0.36f, 0.24f, species) * lerp(0.85f, 1.25f, rand2);

                        float3 treeUp = normalize(up + (normal - up) * 0.18f);
                        float3 tangent;
                        float3 bitangent;
                        BuildTangentBasis(treeUp, tangent, bitangent);
                        float yaw = rand0 * 6.2831853f;
                        float sinY;
                        float cosY;
                        sincos(yaw, sinY, cosY);
                        float3 side = tangent * cosY + bitangent * sinY;

                        float3 foliageTint;
                        if (species > 0.5f)
                        {
                            // Deep spruce / alpine pine greens
                            foliageTint = lerp(float3(0.055f, 0.115f, 0.048f), float3(0.095f, 0.165f, 0.072f), rand1);
                        }
                        else
                        {
                            // Lush lowland deciduous greens with subtle warm sunlit variations
                            foliageTint = lerp(float3(0.088f, 0.175f, 0.052f), float3(0.185f, 0.215f, 0.068f), rand1);
                        }

                        TreeInstance tree;
                        // Sink root flare slightly into soil so trees are rooted on slopes.
                        tree.worldPos = pos - treeUp * (0.45f / metresPerUnit);
                        tree.height = treeHeightMetres / metresPerUnit;
                        tree.upDir = treeUp;
                        tree.crownRadius = crownMetres / metresPerUnit;
                        tree.sideDir = side;
                        tree.species = species;
                        tree.tint = foliageTint;
                        tree.seedPhase = rand2 * 6.2831853f;
                        treeInstancesOut[treeIndex] = tree;
                    }
                }
            }
        }
    }
}

// =============================================================================================
// Graphics Shaders: Shared GBuffer Output & Varying Types
// =============================================================================================
struct GBufferOut
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
    float depth : SV_Target2;
    float4 material : SV_Target3;
    float4 shadow : SV_Target4;
    float4 emissionAO : SV_Target5;
};

struct TerrainVarying
{
    float4 clip : SV_Position;
    float3 world : TEXCOORD0;
    float4 surfaceInfo : TEXCOORD1; // x: terrainHeight, y: riverMask, z: aridMask, w: forestMask
    float3 detailCoord : TEXCOORD2;
    float3 normalWS : TEXCOORD3;
};

struct WaterVarying
{
    float4 clip : SV_Position;
    float3 world : TEXCOORD0;
    float4 waterInfo : TEXCOORD1; // x: waterDepthMetres, y: riverMask, z: waterHeightMetres, w: validWater
    float3 detailCoord : TEXCOORD2;
    float3 normalWS : TEXCOORD3;
};

struct PropVarying
{
    float4 clip : SV_Position;
    float3 world : TEXCOORD0;
    float3 normalWS : TEXCOORD1;
    float3 colorTint : TEXCOORD2;
    float4 extra : TEXCOORD3; // x: kind (0=rock, 1=crag, 2=trunk, 3=foliage), y: moss/strata, z: ao, w: heightMetres
};

float3 ComputeDetailCoordinates(float3 cubePos)
{
    return (cubePos - focus) * 8388608.0f + frac(focus * 65536.0f) * 128.0f;
}

// Planetary terminator + analytical horizon shadow so night side and grazed cliffs shade physically.
float ComputePlanetarySunVisibility(float3 upDir, float3 surfaceNormal, float altitudeMetres)
{
    float sunCos = dot(upDir, sunDirection);
    float horizonDip = -sqrt(max(altitudeMetres, 0.0f) * (2.0f * 6371000.0f + max(altitudeMetres, 0.0f))) /
                       (6371000.0f + max(altitudeMetres, 0.0f));
    float dayMask = smoothstep(horizonDip - 0.035f, horizonDip + 0.045f, sunCos);
    float slopeSelfShadow = smoothstep(-0.08f, 0.14f, dot(surfaceNormal, sunDirection));
    return saturate(dayMask * slopeSelfShadow);
}

// =============================================================================================
// Pass 5A: Terrain Vertex & Pixel Shaders (8x8 Geomorphing Mesh, Strata, Biomes, Snow)
// =============================================================================================
TerrainVarying TerrainVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint slot = terrainPool.Load(DrawTerrainListAddress(instanceId));
    uint cell = vertexId / 6u;
    uint corner = vertexId % 6u;

    uint2 cellCoord = uint2(cell % kGridCells, cell / kGridCells);
    uint2 cornerOffset = uint2(0u, 0u);
    if (corner == 1u || corner == 2u || corner == 4u)
    {
        cornerOffset.x = 1u;
    }
    if (corner == 2u || corner >= 4u)
    {
        cornerOffset.y = 1u;
    }

    uint2 grid = cellCoord + cornerOffset;
    GroundSampleData v = LoadGroundVertexFromBuffer(terrainPool, slot, grid);

    // Compute smooth per-vertex geometric normal from neighbors within the 9x9 tile.
    uint leftX = grid.x;
    if (grid.x > 0u)
    {
        leftX = grid.x - 1u;
    }
    uint rightX = grid.x;
    if (grid.x < kGridCells)
    {
        rightX = grid.x + 1u;
    }
    uint downY = grid.y;
    if (grid.y > 0u)
    {
        downY = grid.y - 1u;
    }
    uint upY = grid.y;
    if (grid.y < kGridCells)
    {
        upY = grid.y + 1u;
    }

    uint2 leftGrid = uint2(leftX, grid.y);
    uint2 rightGrid = uint2(rightX, grid.y);
    uint2 downGrid = uint2(grid.x, downY);
    uint2 upGrid = uint2(grid.x, upY);

    float3 posL = LoadGroundVertexFromBuffer(terrainPool, slot, leftGrid).worldPos;
    float3 posR = LoadGroundVertexFromBuffer(terrainPool, slot, rightGrid).worldPos;
    float3 posD = LoadGroundVertexFromBuffer(terrainPool, slot, downGrid).worldPos;
    float3 posU = LoadGroundVertexFromBuffer(terrainPool, slot, upGrid).worldPos;

    float3 upDir = normalize(v.worldPos + eyeFromFocus + normalize(focus) * radius);
    float3 geomNormal = cross(posR - posL, posU - posD);
    float geomLen = length(geomNormal);
    if (geomLen > 1e-8f)
    {
        geomNormal /= geomLen;
        if (dot(geomNormal, upDir) < 0.0f)
        {
            geomNormal = -geomNormal;
        }
    }
    else
    {
        geomNormal = upDir;
    }

    TerrainVarying o;
    o.world = v.worldPos;
    o.surfaceInfo = float4(v.terrainHeight, v.riverMask, v.aridMask, v.forestMask);
    o.detailCoord = ComputeDetailCoordinates(v.cubePos);
    o.normalWS = geomNormal;
    o.clip = mul(float4(v.worldPos, 1.0f), viewProjection);
    return o;
}

GBufferOut TerrainPS(TerrainVarying input)
{
    float3 upDir = normalize(input.world + eyeFromFocus + normalize(focus) * radius);
    float3 baseNormal = normalize(input.normalWS);

    float height = input.surfaceInfo.x;
    float altitudeAboveSea = height - seaLevelOffset;
    float riverMask = saturate(input.surfaceInfo.y);
    float aridMask = saturate(input.surfaceInfo.z);
    float forestMask = saturate(input.surfaceInfo.w);

    float distanceMetres = length(input.world) * metresPerUnit;
    float footprint = max(length(ddx(input.detailCoord)), length(ddy(input.detailCoord)));

    // Strictly band-limited multi-octave grain (no sub-pixel Nyquist aliasing).
    float grain = 0.0f;
    float freq = 0.5f;
    [unroll]
    for (uint oct = 0u; oct < 4u; ++oct)
    {
        float nyquistFade = 1.0f - smoothstep(0.16f, 0.42f, footprint * freq);
        if (nyquistFade > 0.001f)
        {
            float3 q = input.detailCoord * freq;
            float sampleVal = TextureNoise::Perlin(q.x, q.y, q.z, seed + oct * 701u, 128);
            grain += nyquistFade * sampleVal * (0.48f / float(1u << oct));
        }
        freq *= 3.2f;
    }

    // Sedimentary rock strata banding (inspired by mote's beds_at).
    float strataNoise = TextureNoise::Perlin(input.detailCoord.x * 0.008f, input.detailCoord.y * 0.008f,
                                             input.detailCoord.z * 0.008f, seed ^ 0x3819u, 128);
    float bedDepth = height + strataNoise * 38.0f;
    float bedWaveA = sin(bedDepth * (6.2831853f / 36.0f));
    float bedWaveB = sin(bedDepth * (6.2831853f / 11.5f) + 1.3f);
    float bedWaveC = sin(bedDepth * (6.2831853f / 3.4f) + 2.7f);
    float strataTone = (0.45f * bedWaveA + 0.35f * bedWaveB + 0.20f * bedWaveC) * saturate(cliffStrength);
    float rustTone = sin(bedDepth * (6.2831853f / 27.0f) + 4.1f);

    float slopeCos = dot(baseNormal, upDir);
    float flatMask = smoothstep(0.62f, 0.88f, slopeCos + 0.08f * grain);
    float cliffFaceMask = 1.0f - smoothstep(0.55f, 0.84f, slopeCos);
    float alpineMask = smoothstep(1450.0f, 2750.0f, altitudeAboveSea);
    float latitude = abs(upDir.y);

    // Physically plausible linear PBR albedos (calibrated to mote's skin.wgsl).
    float3 rockBase = lerp(float3(0.24f, 0.23f, 0.215f), float3(0.32f, 0.23f, 0.165f), 0.5f + 0.5f * rustTone);
    float3 rockColor = rockBase * (1.0f + 0.42f * strataTone) * (1.0f + 0.35f * grain);

    float3 soilColor = float3(0.145f, 0.102f, 0.064f) * (1.0f + 0.38f * grain);
    float3 meadowColor = lerp(float3(0.082f, 0.145f, 0.042f), float3(0.155f, 0.188f, 0.058f), saturate(0.5f + grain));
    float3 forestCanopyColor = lerp(float3(0.048f, 0.095f, 0.036f), float3(0.085f, 0.135f, 0.048f), saturate(0.5f + grain));
    float3 sandColor = float3(0.44f, 0.34f, 0.215f) * (1.0f + 0.22f * grain);
    float3 beachSand = float3(0.38f, 0.33f, 0.24f) * (1.0f + 0.24f * grain);
    float3 riverGravel = float3(0.175f, 0.162f, 0.148f) * (1.0f + 0.36f * grain);
    float3 seabedColor = lerp(float3(0.035f, 0.055f, 0.068f), float3(0.19f, 0.18f, 0.14f), smoothstep(-140.0f, -2.0f, altitudeAboveSea));

    float farForestBlend = smoothstep(800.0f, 4200.0f, distanceMetres);
    float3 grassOrForest = lerp(meadowColor, forestCanopyColor, forestMask * lerp(0.42f, 0.88f, farForestBlend));

    float3 surfaceColor = lerp(rockColor, soilColor, flatMask * 0.45f);
    surfaceColor = lerp(surfaceColor, grassOrForest, flatMask * (1.0f - 0.80f * alpineMask) * (1.0f - 0.88f * aridMask));
    surfaceColor = lerp(surfaceColor, sandColor, aridMask * smoothstep(0.55f, 0.82f, slopeCos) * (1.0f - 0.6f * alpineMask));

    float beachMask = (1.0f - smoothstep(2.0f, 22.0f, altitudeAboveSea)) * smoothstep(-6.0f, 1.0f, altitudeAboveSea) * flatMask;
    surfaceColor = lerp(surfaceColor, beachSand, beachMask * 0.82f);

    float riverbankMask = smoothstep(0.04f, 0.35f, riverMask);
    surfaceColor = lerp(surfaceColor, riverGravel, riverbankMask * 0.85f);

    if (altitudeAboveSea < 0.0f)
    {
        float submerge = smoothstep(0.0f, -18.0f, altitudeAboveSea);
        surfaceColor = lerp(surfaceColor, seabedColor, submerge);
    }

    float snowFactor = altitudeAboveSea / 3150.0f + 1.45f * smoothstep(0.62f, 0.96f, latitude);
    float snowMask = smoothstep(0.84f, 1.08f, snowFactor + 0.12f * grain) * smoothstep(0.50f, 0.78f, slopeCos);
    float3 snowColor = float3(0.82f, 0.85f, 0.90f) * (1.0f + 0.06f * grain);
    surfaceColor = lerp(surfaceColor, snowColor, snowMask);

    // Band-limited tangent-space micro-normal evaluated directly in detailCoord (metre-scale).
    // Never divides by ddx(input.world) in scene units, preventing close-up FP32 normal explosion.
    float3 perturbedNormal = baseNormal;
    float microFade = (1.0f - smoothstep(80.0f, 260.0f, distanceMetres)) *
                      (1.0f - smoothstep(0.18f, 0.45f, footprint * 1.4f));
    if (microFade > 0.005f)
    {
        float3 tangent;
        float3 bitangent;
        BuildTangentBasis(baseNormal, tangent, bitangent);

        float3 pCenter = input.detailCoord * 1.4f;
        const float eps = 0.08f;
        float h0 = TextureNoise::Perlin(pCenter.x, pCenter.y, pCenter.z, seed ^ 0x2417u, 128);
        float hx = TextureNoise::Perlin(pCenter.x + tangent.x * eps, pCenter.y + tangent.y * eps,
                                        pCenter.z + tangent.z * eps, seed ^ 0x2417u, 128);
        float hz = TextureNoise::Perlin(pCenter.x + bitangent.x * eps, pCenter.y + bitangent.y * eps,
                                        pCenter.z + bitangent.z * eps, seed ^ 0x2417u, 128);
        float dHdx = clamp((hx - h0) / eps, -2.5f, 2.5f);
        float dHdz = clamp((hz - h0) / eps, -2.5f, 2.5f);
        float bumpStrength = lerp(0.14f, 0.24f, cliffFaceMask) * (1.0f - 0.55f * snowMask) * microFade;
        perturbedNormal = normalize(baseNormal - (tangent * dHdx + bitangent * dHdz) * bumpStrength);
    }

    if (cliffFaceMask > 0.05f && cliffStrength > 0.0f)
    {
        float strataFade = 1.0f - smoothstep(4000.0f, 18000.0f, distanceMetres);
        perturbedNormal = normalize(perturbedNormal + upDir * (strataTone * 0.18f * cliffFaceMask * strataFade));
    }

    float roughness = lerp(0.92f, 0.78f, cliffFaceMask);
    roughness = lerp(roughness, 0.65f, snowMask);
    roughness = lerp(roughness, 0.42f, smoothstep(0.20f, 0.50f, riverMask));
    // Geometric specular AA: keep roughness higher where sub-pixel grain is filtered out.
    roughness = saturate(roughness + 0.06f * smoothstep(0.15f, 0.50f, footprint));

    float sunVisibility = ComputePlanetarySunVisibility(upDir, perturbedNormal, max(altitudeAboveSea, 0.0f));
    float cavityAo = saturate(0.72f + 0.28f * slopeCos + 0.10f * grain) * (1.0f - 0.18f * forestMask);

    GBufferOut o;
    o.color = float4(saturate(surfaceColor), 1.0f);
    o.normal = float4(perturbedNormal * 0.5f + 0.5f, 1.0f);
    o.depth = input.clip.z;
    o.material = float4(0.0f, roughness, 0.04f, 11.0f);
    o.shadow = float4(1.0f, 0.08f, sunVisibility, 0.0f);
    o.emissionAO = float4(0.0f, 0.0f, 0.0f, cavityAo);
    return o;
}

// =============================================================================================
// Pass 5B: Procedural Ocean & River Water Surface (Beer-Lambert Optics, Waves, Shore Foam)
// =============================================================================================
WaterVarying WaterVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    uint slot = terrainPool.Load(DrawWaterListAddress(instanceId));
    uint cell = vertexId / 6u;
    uint corner = vertexId % 6u;

    uint2 cellCoord = uint2(cell % kGridCells, cell / kGridCells);
    uint2 cornerOffset = uint2(0u, 0u);
    if (corner == 1u || corner == 2u || corner == 4u)
    {
        cornerOffset.x = 1u;
    }
    if (corner == 2u || corner >= 4u)
    {
        cornerOffset.y = 1u;
    }

    uint2 grid = cellCoord + cornerOffset;
    GroundSampleData v = LoadGroundVertexFromBuffer(terrainPool, slot, grid);

    float surfaceHeight = v.waterHeight;
    float validWater = 1.0f;
    if (surfaceHeight <= kNoWaterHeight * 0.5f)
    {
        surfaceHeight = seaLevelOffset;
        if (v.terrainHeight > seaLevelOffset + 2.0f)
        {
            validWater = 0.0f;
            surfaceHeight = v.terrainHeight - 4.0f;
        }
    }

    float3 waterWorldPos = SphereRelativePosition(v.cubePos, surfaceHeight);
    float3 upDir = normalize(waterWorldPos + eyeFromFocus + normalize(focus) * radius);
    float waterDepth = max(surfaceHeight - v.terrainHeight, 0.0f);

    WaterVarying o;
    o.world = waterWorldPos;
    o.waterInfo = float4(waterDepth, v.riverMask, surfaceHeight, validWater);
    o.detailCoord = ComputeDetailCoordinates(v.cubePos);
    o.normalWS = upDir;
    o.clip = mul(float4(waterWorldPos, 1.0f), viewProjection);
    return o;
}

GBufferOut WaterPS(WaterVarying input)
{
    float waterDepth = input.waterInfo.x;
    float riverMask = saturate(input.waterInfo.y);
    float waterHeight = input.waterInfo.z;
    float validWater = input.waterInfo.w;

    if (validWater < 0.25f || waterDepth <= 0.05f)
    {
        discard;
    }

    float3 upDir = normalize(input.normalWS);
    float3 tangent;
    float3 bitangent;
    BuildTangentBasis(upDir, tangent, bitangent);

    float distanceMetres = length(input.world) * metresPerUnit;
    float footprint = max(length(ddx(input.detailCoord)), length(ddy(input.detailCoord)));

    // Strictly band-limited multi-scale waves (prevents grazing and close/far specular flicker).
    float fadeSwell = (1.0f - smoothstep(0.18f, 0.65f, footprint * 0.24f)) *
                      (1.0f - smoothstep(12000.0f, 90000.0f, distanceMetres));
    float fadeRipple = (1.0f - smoothstep(0.14f, 0.45f, footprint * 0.85f)) *
                       (1.0f - smoothstep(450.0f, 2200.0f, distanceMetres));

    float flowSpeed = lerp(0.45f, 1.45f, riverMask);
    float3 wavePosA = input.detailCoord * 0.24f + float3(timeSeconds * 0.35f * flowSpeed, 0.0f, timeSeconds * 0.22f * flowSpeed);
    float3 wavePosB = input.detailCoord * 0.85f - float3(timeSeconds * 0.48f * flowSpeed, 0.0f, timeSeconds * 0.39f * flowSpeed);

    const float waveEps = 0.12f;
    float gradX = 0.0f;
    float gradZ = 0.0f;
    if (fadeSwell > 0.005f)
    {
        float hA0 = TextureNoise::Perlin(wavePosA.x, wavePosA.y, wavePosA.z, seed ^ 0x11aaU, 128);
        float hAx = TextureNoise::Perlin(wavePosA.x + tangent.x * waveEps, wavePosA.y + tangent.y * waveEps,
                                         wavePosA.z + tangent.z * waveEps, seed ^ 0x11aaU, 128);
        float hAz = TextureNoise::Perlin(wavePosA.x + bitangent.x * waveEps, wavePosA.y + bitangent.y * waveEps,
                                         wavePosA.z + bitangent.z * waveEps, seed ^ 0x11aaU, 128);
        gradX += ((hAx - hA0) / waveEps) * (0.045f * fadeSwell);
        gradZ += ((hAz - hA0) / waveEps) * (0.045f * fadeSwell);
    }

    float rippleSample = 0.0f;
    if (fadeRipple > 0.005f)
    {
        rippleSample = TextureNoise::Perlin(wavePosB.x, wavePosB.y, wavePosB.z, seed ^ 0x22bbU, 128);
        float hBx = TextureNoise::Perlin(wavePosB.x + tangent.x * waveEps, wavePosB.y + tangent.y * waveEps,
                                         wavePosB.z + tangent.z * waveEps, seed ^ 0x22bbU, 128);
        float hBz = TextureNoise::Perlin(wavePosB.x + bitangent.x * waveEps, wavePosB.y + bitangent.y * waveEps,
                                         wavePosB.z + bitangent.z * waveEps, seed ^ 0x22bbU, 128);
        gradX += ((hBx - rippleSample) / waveEps) * (0.032f * fadeRipple);
        gradZ += ((hBz - rippleSample) / waveEps) * (0.032f * fadeRipple);
    }

    float waveScale = lerp(1.0f, 1.55f, riverMask);
    float3 waveNormal = normalize(upDir - (tangent * gradX + bitangent * gradZ) * waveScale);

    // Beer-Lambert optical absorption from shallow turquoise shore / clear riverbed to deep abyssal ocean.
    float3 shallowBed = lerp(float3(0.28f, 0.25f, 0.17f), float3(0.14f, 0.13f, 0.11f), riverMask);
    float3 absorption = float3(0.42f, 0.12f, 0.055f);
    float3 transmittance = exp(-absorption * min(waterDepth * 0.35f, 40.0f));
    float3 deepScatter = lerp(float3(0.008f, 0.032f, 0.068f), float3(0.018f, 0.062f, 0.074f), riverMask);
    float3 waterAlbedo = lerp(deepScatter, shallowBed * float3(0.65f, 0.92f, 0.96f), transmittance);

    // Shoreline & river rapids foam (band-limited with ripple fade).
    float foamNoise = saturate(0.5f + 0.85f * rippleSample);
    float shoreFoam = (1.0f - smoothstep(0.05f, 2.4f, waterDepth)) * smoothstep(0.32f, 0.78f, foamNoise);
    float rapidFoam = riverMask * smoothstep(0.62f, 0.92f, foamNoise) * 0.45f;
    float foam = saturate(shoreFoam + rapidFoam) * fadeSwell;
    waterAlbedo = lerp(waterAlbedo, float3(0.84f, 0.88f, 0.91f), foam * 0.82f);

    // Toksvig / Geometric Specular Anti-Aliasing: convert filtered sub-pixel wave variance into roughness.
    float filteredWaveVariance = saturate(1.0f - 0.55f * fadeSwell - 0.45f * fadeRipple);
    float viewGrazing = 1.0f - saturate(dot(upDir, normalize(-input.world)));
    float roughness = lerp(0.075f, 0.24f, filteredWaveVariance);
    roughness = max(roughness, 0.12f + 0.14f * viewGrazing * viewGrazing);
    roughness = lerp(roughness, 0.75f, foam);

    float sunVisibility = ComputePlanetarySunVisibility(upDir, waveNormal, max(waterHeight - seaLevelOffset, 0.0f));

    GBufferOut o;
    o.color = float4(saturate(waterAlbedo), 1.0f);
    o.normal = float4(waveNormal * 0.5f + 0.5f, 1.0f);
    o.depth = input.clip.z;
    o.material = float4(0.0f, roughness, 0.02f, 11.0f);
    o.shadow = float4(1.0f, 0.08f, sunVisibility, 0.0f);
    o.emissionAO = float4(0.0f, 0.0f, 0.0f, 1.0f);
    return o;
}

// =============================================================================================
// Pass 5C: Procedural Natural Boulders & Rocks (120 verts = 40 watertight triangles per rock)
// =============================================================================================
float3 EvaluateRockLocalPoint(uint ring, uint seg, float roundness, uint hash)
{
    // 8-sided sculpted 3-ring boulder (bottom rooted, mid bulge, upper shoulder, top crown)
    if (ring == 3u)
    {
        float topTiltX = (TextureNoise::Unit(TextureNoise::Hash(hash + 71u)) - 0.5f) * 0.24f;
        float topTiltZ = (TextureNoise::Unit(TextureNoise::Hash(hash + 73u)) - 0.5f) * 0.24f;
        return float3(topTiltX, 0.96f, topTiltZ);
    }

    float angle = float(seg % 8u) * (6.2831853f / 8.0f) + TextureNoise::Unit(TextureNoise::Hash(hash + 13u)) * 0.6f;
    float s;
    float c;
    sincos(angle, s, c);

    float wobbleA = TextureNoise::Unit(TextureNoise::Hash(hash + (seg % 8u) * 19u + ring * 7u));
    float wobbleB = TextureNoise::Unit(TextureNoise::Hash(hash + (seg % 8u) * 31u + 5u));
    float jagged = lerp(0.32f, 0.11f, roundness);

    float ringRadius = 1.0f;
    float ringHeight = 0.0f;
    if (ring == 0u)
    {
        ringRadius = 0.95f * (1.0f - jagged * 0.5f + wobbleA * jagged);
        ringHeight = -0.45f;
    }
    else if (ring == 1u)
    {
        ringRadius = 1.02f * (1.0f - jagged * 0.4f + wobbleA * jagged);
        ringHeight = 0.24f + (wobbleB - 0.5f) * jagged;
    }
    else
    {
        ringRadius = 0.64f * (1.0f - jagged * 0.5f + wobbleB * jagged);
        ringHeight = 0.72f + (wobbleA - 0.5f) * jagged;
    }

    return float3(c * ringRadius, ringHeight, s * ringRadius);
}

PropVarying RockVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    if (instanceId >= kMaxRockInstances)
    {
        PropVarying emptyOut = (PropVarying)0;
        return emptyOut;
    }

    RockInstance rock = rockInstancesIn[instanceId];
    uint rockHash = TextureNoise::Hash(asuint(rock.tint) ^ asuint(rock.roundness) ^ (instanceId * 747796405u));

    // 8 segments x 5 triangles (lower quad + upper shoulder quad + top crown fan) = 120 vertices
    uint seg = vertexId / 15u;
    uint localTriVert = vertexId % 15u;

    static const uint kRingTable[15] = {
        0u, 0u, 1u, 0u, 1u, 1u,
        1u, 1u, 2u, 1u, 2u, 2u,
        2u, 2u, 3u
    };
    static const uint kSegTable[15] = {
        0u, 1u, 1u, 0u, 1u, 0u,
        0u, 1u, 1u, 0u, 1u, 0u,
        0u, 1u, 0u
    };

    uint ring = kRingTable[localTriVert];
    uint sIdx = seg + kSegTable[localTriVert];

    float3 localP = EvaluateRockLocalPoint(ring, sIdx, rock.roundness, rockHash);
    float3 worldOffset = (rock.axisX * localP.x + rock.axisY * localP.y + rock.axisZ * localP.z) * rock.scale;
    float3 worldPos = rock.worldPos + worldOffset;
    float3 approxNormal = normalize(rock.axisX * localP.x + rock.axisY * max(localP.y + 0.15f, -0.5f) + rock.axisZ * localP.z);

    // mote stone_tint palette (warm granite, cool slate, weathered basalt)
    float3 baseTint = lerp(float3(0.165f, 0.158f, 0.148f), float3(0.365f, 0.332f, 0.285f), rock.tint);
    baseTint *= lerp(float3(1.06f, 0.97f, 0.88f), float3(0.93f, 1.00f, 1.06f), frac(rock.tint * 7.31f));

    PropVarying o;
    o.world = worldPos;
    o.normalWS = approxNormal;
    o.colorTint = baseTint;
    o.extra = float4(0.0f, rock.mossiness, saturate(0.45f + 0.55f * (localP.y + 0.45f)), 0.0f);
    o.clip = mul(float4(worldPos, 1.0f), viewProjection);
    return o;
}

// =============================================================================================
// Pass 5D: Stratified Cliff Crags & Overhangs (120 verts = 40 watertight triangles per crag)
// =============================================================================================
PropVarying CragVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    if (instanceId >= kMaxCragInstances)
    {
        PropVarying emptyOut = (PropVarying)0;
        return emptyOut;
    }

    CragInstance crag = cragInstancesIn[instanceId];
    uint cragHash = TextureNoise::Hash(asuint(crag.tint) ^ (instanceId * 277803737u));

    // 8 segments x 5 triangles (overhang lower band + lip band + top cap) = 120 vertices
    uint seg = vertexId / 15u;
    uint localIdx = vertexId % 15u;

    static const uint kBandRing[15] = {
        0u, 0u, 1u, 0u, 1u, 1u,
        1u, 1u, 2u, 1u, 2u, 2u,
        2u, 2u, 3u
    };
    static const uint kBandSeg[15] = {
        0u, 1u, 1u, 0u, 1u, 0u,
        0u, 1u, 1u, 0u, 1u, 0u,
        0u, 1u, 0u
    };
    uint ring = kBandRing[localIdx];
    uint sIdx = (seg + kBandSeg[localIdx]) % 8u;

    float angle = float(sIdx) * (6.2831853f / 8.0f);
    float s;
    float c;
    sincos(angle, s, c);

    float jitter = TextureNoise::Unit(TextureNoise::Hash(cragHash + sIdx * 23u + ring * 11u));
    float sideSpread = 1.25f * (0.78f + 0.38f * jitter);
    float outPush = 0.0f;
    float vertPos = 0.0f;
    if (ring == 0u)
    {
        // Deep rooted underside tapering inward (creates dramatic overhang!)
        outPush = (0.35f + 0.45f * max(c, 0.0f)) * (1.0f - 0.35f * crag.overhang);
        vertPos = -0.65f;
        sideSpread *= 0.82f;
    }
    else if (ring == 1u)
    {
        // Dramatic jutting overhang lip
        outPush = (0.75f + 0.85f * max(c, -0.2f)) * (0.85f + 0.55f * crag.overhang);
        vertPos = 0.15f + (jitter - 0.5f) * 0.22f;
        sideSpread *= 1.15f;
    }
    else if (ring == 2u)
    {
        // Sloped top ledge rim
        outPush = (0.20f + 0.45f * max(c, 0.0f)) * 0.7f;
        vertPos = 0.72f + (jitter - 0.5f) * 0.15f;
        sideSpread *= 0.65f;
    }
    else
    {
        // Closed top ledge center
        outPush = 0.15f;
        vertPos = 0.82f;
        sideSpread = 0.0f;
    }

    float3 localOffset = crag.normalDir * (outPush * crag.scale) +
                         crag.sideDir * (s * sideSpread * crag.scale) +
                         crag.upDir * (vertPos * crag.scale);
    float3 worldPos = crag.worldPos + localOffset;
    float3 approxNormal = normalize(crag.normalDir * max(c, 0.15f) + crag.sideDir * s + crag.upDir * (vertPos * 0.8f));

    float3 cragColor = lerp(float3(0.22f, 0.20f, 0.18f), float3(0.32f, 0.24f, 0.17f), crag.tint);

    PropVarying o;
    o.world = worldPos;
    o.normalWS = approxNormal;
    o.colorTint = cragColor;
    o.extra = float4(1.0f, crag.strataOffset + vertPos * crag.scale * metresPerUnit, saturate(0.35f + 0.65f * (vertPos + 0.65f)), 0.0f);
    o.clip = mul(float4(worldPos, 1.0f), viewProjection);
    return o;
}

// =============================================================================================
// Pass 5E: Procedural Grounded Trees (120 verts = 40 triangles: Trunk + 3 Foliage Tiers)
// =============================================================================================
PropVarying TreeVS(uint vertexId : SV_VertexID, uint instanceId : SV_InstanceID)
{
    if (instanceId >= kMaxTreeInstances)
    {
        PropVarying emptyOut = (PropVarying)0;
        return emptyOut;
    }

    TreeInstance tree = treeInstancesIn[instanceId];
    float3 bitangent = cross(tree.upDir, tree.sideDir);
    float windSway = sin(timeSeconds * 1.45f + tree.seedPhase) * 0.045f * tree.height;

    float3 localPos = float3(0.0f, 0.0f, 0.0f);
    float3 localNormal = float3(0.0f, 1.0f, 0.0f);
    float3 colorTint = tree.tint;
    float partKind = 3.0f; // 2 = bark trunk, 3 = foliage
    float ao = 1.0f;

    if (vertexId < 36u)
    {
        // Tapered 6-sided bark trunk (6 quads = 36 verts)
        partKind = 2.0f;
        uint seg = vertexId / 6u;
        uint triVert = vertexId % 6u;
        static const uint kSegOff[6] = { 0u, 1u, 1u, 0u, 1u, 0u };
        static const uint kTopOff[6] = { 0u, 0u, 1u, 0u, 1u, 1u };

        uint sIdx = (seg + kSegOff[triVert]) % 6u;
        float topMask = float(kTopOff[triVert]);
        float angle = float(sIdx) * (6.2831853f / 6.0f);
        float s;
        float c;
        sincos(angle, s, c);

        float trunkBottomR = tree.crownRadius * 0.16f;
        float trunkTopR = tree.crownRadius * 0.055f;
        float r = lerp(trunkBottomR, trunkTopR, topMask);
        float h = lerp(0.0f, tree.height * 0.68f, topMask);

        localPos = float3(c * r, h, s * r);
        localNormal = normalize(float3(c, 0.15f, s));
        colorTint = float3(0.145f, 0.105f, 0.072f);
        ao = lerp(0.45f, 0.85f, topMask);
    }
    else
    {
        // 36 trunk verts + 84 foliage verts = 120 verts (40 triangles).
        // Foliage consists of 4 stacked 7-sided organic cones/canopy lobes (4 * 7 * 3 = 84 verts).
        uint foliageIdx = vertexId - 36u;
        uint tier = foliageIdx / 21u;        // 0..3
        uint tierVert = foliageIdx % 21u;    // 0..20
        uint seg = tierVert / 3u;            // 0..6
        uint corner = tierVert % 3u;         // 0=baseA, 1=baseB, 2=apex

        float tierT = float(tier) / 3.0f;
        float phaseRot = float(tier) * 0.72f + tree.seedPhase;

        float baseH;
        float apexH;
        float tierR;
        if (tree.species > 0.5f)
        {
            // Alpine conifer / spruce: classic layered drooping tiers narrowing to a sharp spire
            baseH = tree.height * lerp(0.22f, 0.74f, tierT);
            apexH = tree.height * lerp(0.56f, 1.04f, tierT);
            tierR = tree.crownRadius * lerp(1.12f, 0.42f, tierT);
        }
        else
        {
            // Broadleaf woodland tree: wider overlapping crown lobes
            baseH = tree.height * lerp(0.36f, 0.72f, tierT);
            apexH = tree.height * lerp(0.76f, 1.02f, tierT);
            tierR = tree.crownRadius * lerp(1.05f, 0.72f, tierT) * (1.0f + 0.15f * sin(tierT * 3.14159f));
        }

        if (corner == 2u)
        {
            localPos = float3(0.0f, apexH, 0.0f);
            localNormal = float3(0.0f, 1.0f, 0.0f);
            ao = lerp(0.72f, 1.0f, tierT);
        }
        else
        {
            uint sIdx = (seg + corner) % 7u;
            float angle = float(sIdx) * (6.2831853f / 7.0f) + phaseRot;
            float s;
            float c;
            sincos(angle, s, c);
            float radialJitter = 0.84f + 0.30f * frac(sin(float(sIdx * 17u + tier * 31u) + tree.seedPhase) * 43758.5453f);
            float r = tierR * radialJitter;
            localPos = float3(c * r, baseH, s * r);
            localNormal = normalize(float3(c * 0.85f, 0.55f, s * 0.85f));
            ao = lerp(0.42f, 0.78f, tierT);
        }
        colorTint = tree.tint * lerp(0.78f, 1.16f, tierT);
    }

    float swayWeight = saturate(localPos.y / max(tree.height, 1e-6f));
    float3 worldPos = tree.worldPos +
                      tree.sideDir * (localPos.x + windSway * swayWeight * swayWeight) +
                      tree.upDir * localPos.y +
                      bitangent * localPos.z;
    float3 worldNormal = normalize(tree.sideDir * localNormal.x + tree.upDir * localNormal.y + bitangent * localNormal.z);

    PropVarying o;
    o.world = worldPos;
    o.normalWS = worldNormal;
    o.colorTint = colorTint;
    o.extra = float4(partKind, 0.0f, ao, 0.0f);
    o.clip = mul(float4(worldPos, 1.0f), viewProjection);
    return o;
}

// =============================================================================================
// Shared Pixel Shader for Procedural Props (Rocks, Cliff Crags, Trees)
// =============================================================================================
GBufferOut PropPS(PropVarying input)
{
    float3 upDir = normalize(input.world + eyeFromFocus + normalize(focus) * radius);
    float3 faceN = normalize(cross(ddx(input.world), ddy(input.world)));
    float3 smoothN = normalize(input.normalWS);
    if (dot(faceN, smoothN) < 0.0f)
    {
        faceN = -faceN;
    }

    float kind = input.extra.x;
    float3 n = smoothN;
    float3 albedo = input.colorTint;
    float roughness = 0.86f;
    float ao = saturate(input.extra.z);

    float3 grainCoord = input.world * (metresPerUnit * 1.8f);
    float grain = TextureNoise::Perlin(grainCoord.x, grainCoord.y, grainCoord.z, seed ^ 0x7141u, 128);

    if (kind < 0.5f)
    {
        // Natural boulder / stone: sharp faceted highlights + mossy upper surface
        n = normalize(lerp(smoothN, faceN, 0.62f));
        float topFacing = smoothstep(0.58f, 0.88f, dot(n, upDir) + 0.25f * grain);
        float moss = topFacing * input.extra.y;
        float3 mossColor = float3(0.095f, 0.148f, 0.045f) * (1.0f + 0.35f * grain);
        albedo = lerp(albedo * (1.0f + 0.35f * grain), mossColor, moss * 0.72f);
        roughness = lerp(0.76f, 0.93f, moss);
    }
    else if (kind < 1.5f)
    {
        // Cliff crag / overhang: crisp sedimentary rock layers matching hillside beds
        n = normalize(lerp(smoothN, faceN, 0.72f));
        float strata = sin(input.extra.y * (6.2831853f / 14.0f)) * 0.5f +
                       sin(input.extra.y * (6.2831853f / 4.2f)) * 0.3f;
        albedo = albedo * (1.0f + 0.38f * strata) * (1.0f + 0.30f * grain);
        roughness = 0.82f;
    }
    else if (kind < 2.5f)
    {
        // Tree trunk bark
        n = normalize(lerp(smoothN, faceN, 0.45f));
        albedo = albedo * (1.0f + 0.35f * grain);
        roughness = 0.92f;
    }
    else
    {
        // Tree foliage canopy: soft organic normal + sun-dappled variation
        n = normalize(lerp(smoothN, faceN, 0.28f));
        albedo = albedo * (1.0f + 0.28f * grain);
        roughness = 0.84f;
    }

    float sunVisibility = ComputePlanetarySunVisibility(upDir, n, 100.0f);

    GBufferOut o;
    o.color = float4(saturate(albedo), 1.0f);
    o.normal = float4(n * 0.5f + 0.5f, 1.0f);
    o.depth = input.clip.z;
    o.material = float4(0.0f, roughness, 0.04f, 11.0f);
    o.shadow = float4(1.0f, 0.08f, sunVisibility, 0.0f);
    o.emissionAO = float4(0.0f, 0.0f, 0.0f, ao);
    return o;
}
