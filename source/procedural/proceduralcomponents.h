#pragma once

#include "proceduralmath.h"
#include <DirectXMath.h>

struct ProceduralTerrainComponent
{
    Procedural::TerrainSettings Settings;
    uint64_t StreamRevision = 0;
};

// 実行時に生成する地形。シーンやエディターの選択対象に含めない。
struct TerrainChunkComponent
{
    uint64_t Serial = 0;
    uint32_t MeshSource = UINT32_MAX;
    unsigned PlaneLod = 0;
};

struct PlaneChunkComponent
{
    static constexpr unsigned FarLod = 3;
    static constexpr unsigned FarSpan = 2;
    static constexpr int MaxVertexBudgetMultiplier = 4;
    int Radius = 1;
    bool Enabled = true;
    bool AutoLod = true;
    float CullDistance = 0.0f;
    bool FarTiles = false;
    int VertexBudgetMultiplier = 2;
    float PixelNormalStrength = 1.0f;
    bool Solid = false;
    int SolidResolution = 48;
    float SolidSize = 10.0f;
    float SolidHeight = 2.5f;
    float SolidDepth = 0.5f;
};

struct ProceduralMotionComponent
{
    Procedural::MotionTarget Target = Procedural::MotionTarget::Object;
    Procedural::MotionMethod Method = Procedural::MotionMethod::Wave;
    DirectX::XMFLOAT3 Origin{};
    DirectX::XMFLOAT3 Amplitude = {0.0f, 2.0f, 0.0f};
    float Speed = 0.2f;
    float SpatialFrequency = 0.3f;
    uint32_t Seed = 42;
    double Time = 0.0;
    bool Enabled = true;
    bool PreviewInEditor = false;
};
