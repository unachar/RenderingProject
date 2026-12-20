#include "noise.hlsl"

// One toroidal 12x12 window per face and level. A parent splits within
// two parent widths, so its children lie inside +/-6 child widths.
cbuffer Frame : register(b0)
{
    row_major float4x4 viewProjection;
    float3 focus; float altitudeMetric;
    uint slots; uint resetCache; float radius; uint seed;
    float3 eyeFromFocus; float metresPerUnit;
};
RWByteAddressBuffer pool : register(u0);
RWByteAddressBuffer args : register(u1);
ByteAddressBuffer terrain : register(t0);

// Two 32-bit coordinates per key, three compact slot lists, then terrain
// samples. Only the last five levels reserve scatter records (16 per tile).
static const uint LayerSlots = 6 * 144;
static const uint RockLevel = 16;
static const uint Finest = 20;
uint Samples(uint slot) { return slots * 20 + slot * 25 * 16; }
uint StoneAddress(uint slot, uint cell)
{
    return Samples(slots) + ((slot - RockLevel * LayerSlots) * 16 + cell) * 16;
}
float3 Cube(uint face, float2 uv)
{
    float signAxis = (face & 1) ? -1 : 1;
    if (face < 2) return float3(signAxis, signAxis * uv.x, uv.y);
    if (face < 4) return float3(uv.y, signAxis, signAxis * uv.x);
    return float3(signAxis * uv.x, uv.y, signAxis);
}
float2 Project(uint face)
{
    float2 uv = face < 2 ? focus.yz : (face < 4 ? focus.zx : focus.xy);
    return float2((face & 1) ? -uv.x : uv.x, uv.y);
}
float Metric(float3 delta)
{
    return max(altitudeMetric, max(delta.x, max(delta.y, delta.z)));
}
bool Split(uint face, uint2 tile, float width)
{
    float3 center = Cube(face, (tile + 0.5) * width - 1);
    float3 halfSize = abs(Cube(face, width.xx * 0.5) - Cube(face, 0));
    return Metric(abs(center - focus) - halfSize) < 2 * width;
}

[numthreads(1,1,1)]
void Reset(uint3 id : SV_DispatchThreadID)
{
    args.Store4(0, uint4(0,1,1,0));
    args.Store4(16, uint4(96,0,0,0));
    args.Store4(32, uint4(16 * 54,0,0,0));
}

[numthreads(12,12,1)]
void SelectChunks(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint face = group.z % 6, level = group.z / 6;
    uint count = 4u << level;
    float width = 2.0 / count;
    int2 start = clamp(int2(floor((Project(face)+1) / width)) - 6, 0, max(0, int(count)-12));
    uint2 tile = (uint2)start + local.xy;
    uint slot = group.z * 144 + (tile.y % 12) * 12 + tile.x % 12;
    bool active = all(tile < count) &&
        (level == 0 || Split(face, tile >> 1, width * 2)) &&
        (group.z + 6 >= slots / 144 || !Split(face, tile, width));
    uint2 oldKey = resetCache ? 0 : pool.Load2(slot * 8);
    uint2 key = tile + 1;
    if (oldKey.x && (!active || any(key != oldKey)))
        args.InterlockedAdd(12, 1);
    if (!active)
    {
        if (oldKey.x || resetCache) pool.Store2(slot * 8, 0);
        return;
    }
    uint index;
    args.InterlockedAdd(20, 1, index);
    pool.Store((2 * slots + index) * 4, slot);
    if (level >= RockLevel)
    {
        args.InterlockedAdd(36, 1, index);
        pool.Store((4 * slots + index) * 4, slot);
    }
    if (all(oldKey == key)) return;
    pool.Store2(slot * 8, key);
    args.InterlockedAdd(0, 1, index);
    pool.Store((3 * slots + index) * 4, slot);
}

float Fractal(float3 p, uint salt, float frequency, uint octaves, bool ridged)
{
    float sum = 0, norm = 0, amplitude = 1, weight = 1;
    [loop] for (uint i = 0; i < octaves; ++i)
    {
        float3 q = p * frequency;
        float n = TextureNoise::Perlin(q.x,q.y,q.z,TextureNoise::Hash((seed ^ salt) + i * 1013u),0);
        if (ridged)
        {
            n = 1 - abs(n);
            n *= n * weight;
            weight = saturate(n * 2);
        }
        sum += amplitude * n;
        norm += amplitude;
        amplitude *= ridged ? 0.48 : 0.5;
        frequency *= 2.04;
    }
    return saturate(ridged ? sum / norm : 0.5 + 0.8 * sum / norm);
}

// Match PlanetRelief::EarthLike, including its world-direction noise seeds.
float Relief(float3 d)
{
    float3 w = d + 0.23 * (2 * float3(Fractal(d,0x240c1461u,2.45,2,false),
        Fractal(d,0x4565c185u,2.45,2,false),Fractal(d,0x9c35d023u,2.45,2,false)) - 1);
    float c = Fractal(w,0xf9157a13u,1.35,4,false);
    if (c <= 0.535)
    {
        float depth = (0.535 - c) / 0.535;
        return -3200 * (depth + smoothstep(0.04,0.75,depth));
    }
    float land = (c - 0.535) / 0.465;
    float belt = smoothstep(0.025,0.26,land) * smoothstep(0.43,0.85,Fractal(w,0x67619f75u,3.9,3,true));
    float ridge = Fractal(w,0xb1c333b3u,21,5,true);
    return 1450 * land + 6750 * belt * (0.14 + 0.86 * ridge * ridge);
}

// Band-limited relief in metres. Shared cube vertices evaluate identically
// on adjacent faces and across levels, including the parent morph endpoints.
float GroundDetail(float3 cube)
{
    float3 q = cube * 524288.0;
    float h = 0;
    [unroll] for (uint i=0; i<4; ++i)
    {
        h += TextureNoise::Perlin(q.x,q.y,q.z,seed + i*137u,0) * (0.48 / (1u << i));
        q *= 2;
    }
    return h;
}

// Each coarser grid is a subset of the finest one. A parent anchor is
// inherited by exactly one child with the same hash, tilt and metric size.
void Scatter(uint slot, uint2 tile, uint2 cell, uint level, uint face)
{
    uint2 anchor = (tile * 4 + cell) << (Finest - level);
    uint tier = firstbitlow(anchor.x | anchor.y | 16u);
    uint hash = TextureNoise::Hash3(int3(anchor,face),seed ^ 0xa2bd4531u);
    float spacing = radius * metresPerUnit / 8388608.0;
    float2 uv = (0.12 + 0.76 * float2(hash & 255, (hash >> 8) & 255) / 255.0) / (1u << (Finest-level));
    float rockRadius = spacing * (1u << tier) * lerp(0.038,0.143,((hash >> 16) & 255) / 255.0);
    pool.Store4(StoneAddress(slot,cell.y*4+cell.x),uint4(asuint(uv),asuint(rockRadius),hash));
}

[numthreads(5,5,1)]
void Generate(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID)
{
    uint slot = pool.Load((slots * 3 + group.x) * 4);
    uint2 tile = pool.Load2(slot * 8) - 1;
    uint layer = slot / 144;
    uint level = layer / 6;
    int extent = int(8u << level);
    int2 lattice = int2(tile * 4 + local.xy) - extent;
    float3 cube = Cube(layer % 6, float2(lattice) / extent);
    float h = Relief(normalize(cube)) + GroundDetail(cube);
    pool.Store4(Samples(slot) + 16 * (local.y * 5 + local.x), asuint(float4(cube, h)));
    if (level >= RockLevel && all(local.xy < 4))
        Scatter(slot,tile,local.xy,level,layer%6);
}

struct Varying
{
    float4 clip : SV_Position;
    float3 world : TEXCOORD0;
    float height : TEXCOORD1;
    nointerpolation float stone : TEXCOORD2;
    float3 detail : TEXCOORD3;
};
// Keep the periodic material coordinates small as the focus moves. The
// period is a power of two, so recentering never changes the noise phase.
float3 DetailCoordinates(float3 cube)
{
    return (cube-focus)*8388608.0 + frac(focus*65536.0)*128.0;
}
float4 Position(float4 sampleData)
{
    // Subtract before normalizing. Rationalizing the length difference
    // avoids losing centimetres to subtraction of two Earth-sized floats.
    float3 d = sampleData.xyz - focus;
    float len = length(sampleData.xyz), refLen = length(focus);
    float delta = dot(d, sampleData.xyz + focus) / (len + refLen);
    float3 relative = (d - focus * (delta / refLen)) * (radius / len);
    return float4(relative - eyeFromFocus + sampleData.xyz * (sampleData.w / (metresPerUnit * len)), sampleData.w);
}
float4 GroundVertex(uint slot, uint2 grid)
{
    uint level = slot / LayerSlots;
    uint address = Samples(slot) + 16 * (grid.y * 5 + grid.x);
    float4 sampleData = asfloat(terrain.Load4(address));
    float4 p = Position(sampleData);
    // Coarse corners stay fixed. Odd samples collapse onto their parent
    // edge (or the common 00->11 diagonal). At a split all children start
    // exactly on the parent triangles. Both sides use the same cube metric.
    uint offset = 16 * ((grid.x & 1) + 5 * (grid.y & 1));
    if (level && offset)
    {
        float4 a = Position(asfloat(terrain.Load4(address - offset)));
        float4 b = Position(asfloat(terrain.Load4(address + offset)));
        float width = 2.0 / (4u << level);
        float blend = smoothstep(3, 4, Metric(abs(sampleData.xyz - focus)) / width);
        p = lerp(p, (a+b)*0.5, blend);
    }
    return p;
}
Varying DrawVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    uint slot = terrain.Load((2 * slots + instance) * 4);
    uint cell = vertex / 6, corner = vertex % 6;
    uint2 grid = uint2(cell % 4, cell / 4) + uint2(corner == 1 || corner == 2 || corner == 4,
                                                  corner == 2 || corner >= 4);
    float4 p = GroundVertex(slot,grid);
    Varying o;
    o.world = p.xyz;
    o.stone = 0;
    o.detail = DetailCoordinates(asfloat(terrain.Load3(Samples(slot)+16*(grid.y*5+grid.x))));
    o.height = p.w;
    o.clip = mul(float4(o.world,1),viewProjection);
    return o;
}

Varying StoneVS(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    uint slot = terrain.Load((4 * slots + instance) * 4);
    uint cell = vertex / 54, face = (vertex % 54) / 9, corner = vertex % 9;
    uint2 grid = uint2(cell % 4,cell / 4);
    uint4 record = terrain.Load4(StoneAddress(slot,cell));
    float2 uv = asfloat(record.xy);
    // Same diagonal and morph as the triangle supporting the stone.
    float3 a = GroundVertex(slot,grid).xyz;
    float3 b = GroundVertex(slot,grid+1).xyz;
    float3 c = GroundVertex(slot,grid+(uv.x > uv.y ? uint2(1,0) : uint2(0,1))).xyz;
    float3 center = a + min(uv.x,uv.y)*(b-a) + abs(uv.x-uv.y)*(c-a);
    float3 up = normalize(center + eyeFromFocus + normalize(focus)*radius);
    float3 x = normalize(b-a), z = normalize(cross(up,x));
    x = cross(z,up);
    uint hash = record.w;
    uint level = slot / LayerSlots;
    uint2 tile = terrain.Load2(slot*8)-1;
    uint tier = firstbitlow(((tile.x*4+grid.x) | (tile.y*4+grid.y)) << (Finest-level) | 16u);
    float width = 2.0 / (4u << (Finest-tier));
    float3 anchor = asfloat(terrain.Load3(Samples(slot)+16*(grid.y*5+grid.x)));
    float size = asfloat(record.z) / metresPerUnit *
                 (1-smoothstep(2.5,4,Metric(abs(anchor-focus))/width));
    // Two irregular hexagonal rings and a slanted cap. The lower ring
    // penetrates the ground so slopes do not expose a floating flat base.
    bool top = corner == 8;
    bool lower = corner == 0 || corner == 1 || corner == 3;
    uint k = (face + (corner == 1 || corner == 2 || corner == 4 || corner == 7)) % 6;
    float angle = k * 1.04719755 + (hash >> 24) * 0.02454;
    float s,t;
    sincos(angle,s,t);
    float wobble = (TextureNoise::Hash(hash + k) & 255) / 255.0;
    float r = top ? 0 : (lower ? 1 : 0.68) * (0.81 + 0.32*wobble);
    float h = top ? 0.85 : (lower ? -0.51 : 0.31 + 0.32*wobble);
    h *= lerp(0.48,1.35,((hash>>11)&255)/255.0);
    float3 offset = x*(r*t + h*0.19) + z*(r*s*0.78) + up*h;
    Varying o;
    o.world = center + offset*size;
    o.height = 0;
    o.stone = 0.55 + 0.7*((hash>>5)&255)/255.0;
    o.detail = DetailCoordinates(anchor) + offset*size*8388608.0/radius;
    o.clip = mul(float4(o.world,1),viewProjection);
    return o;
}
struct GBuffer
{
    float4 color : SV_Target0;
    float4 normal : SV_Target1;
    float depth : SV_Target2;
    float4 material : SV_Target3;
    float4 shadow : SV_Target4;
    float4 emissionAO : SV_Target5;
};
GBuffer DrawPS(Varying i)
{
    float3 up = normalize(i.world + eyeFromFocus + normalize(focus)*radius);
    float3 n = normalize(cross(ddx(i.world),ddy(i.world)));
    if (!i.stone && dot(n,up)<0) n = -n;
    float3 base = lerp(float3(0.08,0.09,0.065),float3(0.13,0.23,0.08),smoothstep(-80,160,i.height));
    base = lerp(base,float3(0.3,0.26,0.21),smoothstep(800,2800,i.height));
    GBuffer o;
    o.color = float4(lerp(base,0.82.xxx,smoothstep(3400,5100,i.height)),1);
    o.normal = float4(normalize(lerp(up,n,0.65))*0.5+0.5,1);
    if (i.stone > 0)
    {
        o.color = float4(float3(0.24,0.211,0.175)*i.stone,1);
        o.normal = float4(n*0.5+0.5,1);
    }
    o.depth = i.clip.z;
    o.material = float4(0,0.84,0.04,11);
    o.shadow = 0;
    o.emissionAO = float4(0,0,0,1);
    float distanceM = length(i.world)*metresPerUnit;
    float footprint = max(length(ddx(i.detail)),length(ddy(i.detail)));
    if (distanceM < 180)
    {
        float fade = 1-smoothstep(80,180,distanceM);
        float3 q = i.detail*2;
        float grains = 0;
        [unroll] for (uint j=0; j<3; ++j)
        {
            float weight = saturate(1-footprint*(2u << (2*j)));
            grains += weight*TextureNoise::Perlin(q.x,q.y,q.z,seed+j*701u,128);
            q *= 4;
        }
        o.color.rgb *= 1+fade*clamp(grains*0.44,-0.55,0.6);
        // Local sky fill for the editor preview: the existing scene may
        // completely occlude the planet with unrelated meshes overhead.
        float3 sky = normalize(up + float3(0.78,0.04,-0.48));
        float fill = 0.58 + 4.6*saturate(dot(n,sky));
        o.emissionAO.rgb = o.color.rgb * fill * fade;
    }
    return o;
}
