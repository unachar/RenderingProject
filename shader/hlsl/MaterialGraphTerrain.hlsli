#ifndef MATERIAL_GRAPH_TERRAIN_INCLUDED
#define MATERIAL_GRAPH_TERRAIN_INCLUDED

inline float MGTerrainSmooth(float low, float high, float value)
{
    float fraction = clamp((value - low) / (high - low), 0.0f, 1.0f);
    return fraction * fraction * (3.0f - 2.0f * fraction);
}

inline float MGTerrainHash(int x, int y, uint seed)
{
    uint hash = uint(x + 32768) * 0x9e3779b9u ^ uint(y + 32768) * 0x85ebca6bu ^ seed;
    hash = (hash ^ (hash >> 16u)) * 0x7feb352du;
    hash = (hash ^ (hash >> 15u)) * 0x846ca68bu;
    return float(hash >> 8u) / 16777216.0f;
}

inline float MGTerrainNoise(float x, float y, uint seed)
{
    x = clamp(x, -16000.0f, 16000.0f);
    y = clamp(y, -16000.0f, 16000.0f);
    int cellX = int(floor(x));
    int cellY = int(floor(y));
    float blendX = MGTerrainSmooth(0.0f, 1.0f, x - float(cellX));
    float blendY = MGTerrainSmooth(0.0f, 1.0f, y - float(cellY));
    float lower = MGTerrainHash(cellX, cellY, seed) * (1.0f - blendX) +
                  MGTerrainHash(cellX + 1, cellY, seed) * blendX;
    float upper = MGTerrainHash(cellX, cellY + 1, seed) * (1.0f - blendX) +
                  MGTerrainHash(cellX + 1, cellY + 1, seed) * blendX;
    return lower * (1.0f - blendY) + upper * blendY;
}

inline float MGTerrainErosion(float u, float v, float height, float scale, float depth)
{
    float frequency = max(abs(scale), 0.001f);
    float x = u * frequency;
    float y = v * frequency;
    float warp = MGTerrainNoise(x * 0.5f, y * 0.5f, 43u) - 0.5f;
    float drainage = MGTerrainNoise(x + warp, y * 0.6f, 127u);
    float channel = 1.0f - MGTerrainSmooth(0.0f, 0.24f, abs(drainage * 2.0f - 1.0f));
    return max(0.0f, height - channel * max(depth, 0.0f) * clamp(height, 0.0f, 1.0f));
}

inline float MGTerrainCliff(float height, float steps, float width, float strength)
{
    float levels = floor(clamp(steps, 1.0f, 128.0f) + 0.5f);
    float position = height * levels;
    float level = floor(position);
    float edge = clamp(width, 0.001f, 1.0f);
    float terrace = (level + MGTerrainSmooth(1.0f - edge, 1.0f, position - level)) / levels;
    return height + (terrace - height) * clamp(strength, 0.0f, 1.0f);
}

inline float MGTerrainTemperature(float u, float v, float height, float scale, float cooling)
{
    float frequency = max(abs(scale), 0.001f);
    float latitude = abs(clamp(v, 0.0f, 1.0f) * 2.0f - 1.0f);
    float variation = MGTerrainNoise(u * frequency, v * frequency, 173u) - 0.5f;
    return clamp(0.92f - 0.73f * latitude + 0.3f * variation - height * cooling, 0.0f, 1.0f);
}

inline float MGTerrainMoisture(float u, float v, float scale, float bias)
{
    float frequency = max(abs(scale), 0.001f);
    float x = u * frequency;
    float y = v * frequency;
    float moisture = 0.75f * MGTerrainNoise(x, y, 257u) + 0.25f * MGTerrainNoise(x * 2.0f, y * 2.0f, 389u);
    return clamp(moisture + bias, 0.0f, 1.0f);
}

struct MGTerrainWeights
{
    float Desert;
    float Grassland;
    float Snow;
    float Mountain;
};

inline MGTerrainWeights MGTerrainBiome(float temperature, float moisture, float height, float transition)
{
    float width = clamp(transition, 0.001f, 0.3f);
    float snow = 1.0f - MGTerrainSmooth(0.32f - width, 0.32f + width, temperature);
    float mountain = MGTerrainSmooth(0.72f - width, 0.72f + width, height);
    float desert = MGTerrainSmooth(0.60f - width, 0.60f + width, temperature) *
                   (1.0f - MGTerrainSmooth(0.43f - width, 0.43f + width, moisture));
    float lowland = (1.0f - snow) * (1.0f - mountain);
    MGTerrainWeights weights;
    weights.Desert = lowland * desert;
    weights.Grassland = lowland * (1.0f - desert);
    weights.Snow = snow;
    weights.Mountain = (1.0f - snow) * mountain;
    return weights;
}

struct MGWarpedUV
{
    float U;
    float V;
};

inline MGWarpedUV MGProceduralUVWarp(float u, float v, float scale, float strength, float seedValue)
{
    float frequency = max(abs(scale), 0.001f);
    uint seed = uint(clamp(seedValue, 0.0f, 16777215.0f));
    float x = u * frequency;
    float y = v * frequency;
    MGWarpedUV warped;
    warped.U = u + (MGTerrainNoise(x, y, seed) * 2.0f - 1.0f) * strength;
    warped.V = v + (MGTerrainNoise(x, y, seed ^ 0x9e3779b9u) * 2.0f - 1.0f) * strength;
    return warped;
}

inline float MGProceduralCellEdges(float u, float v, float scale, float width, float jitter)
{
    float frequency = max(abs(scale), 0.001f);
    float x = clamp(u * frequency, -16000.0f, 16000.0f);
    float y = clamp(v * frequency, -16000.0f, 16000.0f);
    int cellX = int(floor(x));
    int cellY = int(floor(y));
    float localX = x - float(cellX);
    float localY = y - float(cellY);
    float spread = 0.75f * clamp(jitter, 0.0f, 1.0f);
    float nearest = 100.0f;
    float second = 100.0f;
    for (int row = -1; row <= 1; ++row)
    {
        for (int column = -1; column <= 1; ++column)
        {
            float dx = float(column) + 0.5f + (MGTerrainHash(cellX + column, cellY + row, 719u) - 0.5f) * spread - localX;
            float dy = float(row) + 0.5f + (MGTerrainHash(cellX + column, cellY + row, 821u) - 0.5f) * spread - localY;
            float squared = dx * dx + dy * dy;
            second = min(second, max(squared, nearest));
            nearest = min(nearest, squared);
        }
    }
    float gap = sqrt(second) - sqrt(nearest);
    float edge = clamp(width, 0.001f, 1.0f);
    return 1.0f - MGTerrainSmooth(edge * 0.5f, edge, gap);
}

inline float MGProceduralRockStrata(float x, float y, float z, float layers, float width, float undulation)
{
    float frequency = max(abs(layers), 0.001f);
    float coarse = MGTerrainNoise(x * 0.65f, z * 0.65f, 911u) - 0.5f;
    float fine = MGTerrainNoise(x * 2.6f, z * 2.6f, 919u) - 0.5f;
    float phase = y * frequency + (coarse + fine * 0.2f) * undulation;
    float fraction = phase - floor(phase);
    float distanceToSeam = min(fraction, 1.0f - fraction);
    float halfWidth = 0.5f * clamp(width, 0.002f, 1.0f);
    return 1.0f - MGTerrainSmooth(halfWidth * 0.55f, halfWidth, distanceToSeam);
}

#ifndef __cplusplus
inline float2 MGProceduralUVWarpVector(float2 uv, float scale, float strength, float seed)
{
    MGWarpedUV warped = MGProceduralUVWarp(uv.x, uv.y, scale, strength, seed);
    return float2(warped.U, warped.V);
}

inline float MGProceduralCellEdgesVector(float2 uv, float scale, float width, float jitter)
{
    return MGProceduralCellEdges(uv.x, uv.y, scale, width, jitter);
}

inline float MGProceduralRockStrataVector(float3 position, float layers, float width, float undulation)
{
    return MGProceduralRockStrata(position.x, position.y, position.z, layers, width, undulation);
}

inline float4 MGTerrainBiomeVector(float temperature, float moisture, float height, float transition)
{
    MGTerrainWeights weights = MGTerrainBiome(temperature, moisture, height, transition);
    return float4(weights.Desert, weights.Grassland, weights.Snow, weights.Mountain);
}
#endif

#endif
