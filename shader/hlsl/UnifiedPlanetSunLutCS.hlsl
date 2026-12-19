#ifndef UNIFIED_PLANET_SUN_LUT_CS_HLSL
#define UNIFIED_PLANET_SUN_LUT_CS_HLSL

#include "UnifiedPlanetSunLut.hlsli"

// The same grid resource is UAV during build, then a read-only SRV during
// query. Keep it and the metadata tied to one allocation/generation.
// Clear all metadata before building and bind the same key and writable
// view until publication. UAV barrier after Build and after Publish, then
// make the grid visible to the query SRV. No concurrent query and rebuild.
// Never reuse an epoch for a different resource, or consume non-Ok columns.
static const uint PlanetSunGeometryHeader = 0u;
static const uint PlanetSunLayoutHeader = 16u;
static const uint PlanetSunStatusHeader = 32u;
static const uint PlanetSunCompleted = 32u;
static const uint PlanetSunPublishedEpoch = 36u;
static const uint PlanetSunErrorFlags = 40u;
static const uint PlanetSunMetadataBytes = 48u;

cbuffer PlanetSunLutConstants : register(b0)
{
    UnifiedPlanetSunLutKey PlanetSunBuildKey;
};

StructuredBuffer<UnifiedPlanetSunLutQuery> PlanetSunQueries : register(t0);
StructuredBuffer<float4> PlanetSunReadGrid : register(t1);
RWStructuredBuffer<float4> PlanetSunBuildGrid : register(u0);
RWByteAddressBuffer PlanetSunMetadata : register(u1);
RWStructuredBuffer<UnifiedPlanetSunLutResult> PlanetSunResults : register(u2);

bool PlanetSunMetadataBound()
{
    uint bytes;
    PlanetSunMetadata.GetDimensions(bytes);
    return bytes >= PlanetSunMetadataBytes;
}

bool PlanetSunBuildBound(UnifiedPlanetSunLutKey key)
{
    uint count, stride;
    PlanetSunBuildGrid.GetDimensions(count,stride);
    return UnifiedPlanetSunLutValidKey(key) && stride == 16u && count >= key.Width*key.Height;
}

bool PlanetSunExactHeaders(UnifiedPlanetSunLutKey key)
{
    return all(PlanetSunMetadata.Load4(PlanetSunGeometryHeader) == UnifiedPlanetSunLutGeometryKey(key)) &&
           all(PlanetSunMetadata.Load4(PlanetSunLayoutHeader) == UnifiedPlanetSunLutLayoutKey(key));
}

// Dispatch (ceil(width*height/64),1,1) once. A group counts its active texels
// once, even if an individual integral intentionally marks a tap unusable.
[numthreads(64, 1, 1)]
void BuildPlanetSunLut(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (any(group.yz != 0u) || !PlanetSunMetadataBound())
        return;
    const UnifiedPlanetSunLutKey key = PlanetSunBuildKey;
    uint ignored;
    if (!PlanetSunBuildBound(key))
    {
        if (group.x == 0u && lane == 0u)
            PlanetSunMetadata.InterlockedOr(PlanetSunErrorFlags,2u,ignored);
        return;
    }
    const uint count = key.Width*key.Height;
    if (group.x >= (count+63u)/64u)
        return;
    const uint first = group.x*64u;
    const uint index = first+lane;
    if (index < count)
    {
        const uint2 texel = uint2(index%key.Width,index/key.Width);
        PlanetSunBuildGrid[index] = UnifiedPlanetSunLutBuildTexel(key,texel);
    }
    if (lane == 0u)
    {
        if (group.x == 0u)
        {
            PlanetSunMetadata.Store4(PlanetSunGeometryHeader,UnifiedPlanetSunLutGeometryKey(key));
            PlanetSunMetadata.Store4(PlanetSunLayoutHeader,UnifiedPlanetSunLutLayoutKey(key));
        }
        PlanetSunMetadata.InterlockedAdd(PlanetSunCompleted,min(64u,count-first),ignored);
    }
}

[numthreads(1, 1, 1)]
void PublishPlanetSunLut(uint3 id : SV_DispatchThreadID)
{
    if (any(id != 0u) || !PlanetSunMetadataBound())
        return;
    PlanetSunMetadata.Store(PlanetSunPublishedEpoch,0u);
    const UnifiedPlanetSunLutKey key = PlanetSunBuildKey;
    if (!PlanetSunBuildBound(key) || !PlanetSunExactHeaders(key))
        return;
    const uint4 state = PlanetSunMetadata.Load4(PlanetSunStatusHeader);
    if (state.x == key.Width*key.Height && state.z == 0u)
        PlanetSunMetadata.Store(PlanetSunPublishedEpoch,key.Epoch);
}

UnifiedPlanetSunLutResult PlanetSunReadColumn(UnifiedPlanetSunLutQuery request)
{
    UnifiedPlanetSunLutResult result = (UnifiedPlanetSunLutResult)0;
    const UnifiedPlanetSunLutKey key = request.Key;
    // Geometric guard before any lookup. A blocked or uncertain ray never
    // samples an unoccluded column from the table.
    UnifiedPlanetAtmosphereOpticalRay ray;
    result.Status = UnifiedPlanetSunLutVisibleRay(key,request.Altitude,request.Mu,ray);
    if (result.Status != UnifiedAtmosphereOk)
        return result;

    uint count, stride;
    PlanetSunReadGrid.GetDimensions(count,stride);
    result.Status = UnifiedPlanetSunLutNotReady;
    if (!PlanetSunMetadataBound())
        return result;
    const uint4 state = PlanetSunMetadata.Load4(PlanetSunStatusHeader);
    if (state.y == 0u || state.z != 0u)
        return result;
    if (state.y != key.Epoch || !PlanetSunExactHeaders(key))
    {
        result.Status = UnifiedPlanetSunLutKeyMismatch;
        return result;
    }
    if (state.x != key.Width*key.Height || stride != 16u || count < state.x)
        return result;

    bool replaceOzone;
    float ozoneColumn;
    result.Status = UnifiedPlanetSunLutOzoneEdge(key,request.Altitude,ray,replaceOzone,ozoneColumn,result.OzoneEvaluations);
    if (result.Status != UnifiedAtmosphereOk)
        return result;
    const float2 grid = UnifiedPlanetSunLutGrid(key,request.Altitude,ray.LengthMetres);
    float3 columns;
    if (!UnifiedPlanetSunLutInterpolate(PlanetSunReadGrid,key,grid,!replaceOzone,columns))
    {
        result.Status = UnifiedPlanetSunLutInvalidTap;
        return result;
    }
    if (replaceOzone)
        columns.z = ozoneColumn;
    result.Status = UnifiedAtmosphereOk;
    result.Grid = grid;
    result.Columns = float4(columns,1.0f);
    return result;
}

[numthreads(64, 1, 1)]
void QueryPlanetSunLut(uint3 id : SV_DispatchThreadID)
{
    uint requests, requestStride, results, resultStride;
    PlanetSunQueries.GetDimensions(requests,requestStride);
    PlanetSunResults.GetDimensions(results,resultStride);
    if (any(id.yz != 0u) || id.x >= min(requests,results) || requestStride != 48u || resultStride != 32u)
        return;
    PlanetSunResults[id.x] = PlanetSunReadColumn(PlanetSunQueries[id.x]);
}
#endif
