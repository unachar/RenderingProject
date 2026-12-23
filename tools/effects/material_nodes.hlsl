// Evaluates material graph nodes at a list of points, with the runtime program (MODE 0) or generated HLSL (MODE 1).
struct Point
{
    float4 PositionTime;
    float4 NormalPad;
    float4 UV;
};
StructuredBuffer<Point> Points : register(t0);
StructuredBuffer<float4> Programs : register(t1);
RWStructuredBuffer<float4> Results : register(u0);
Texture2D AssetTexture : register(t40);
SamplerState GraphSampler : register(s48);
cbuffer Settings : register(b0) { uint PointCount; uint GraphCount; };

float TruncatedMod(float x, float y) { return x - y * trunc(x / y); }
float2 TruncatedMod(float2 x, float2 y) { return x - y * trunc(x / y); }
float3 TruncatedMod(float3 x, float3 y) { return x - y * trunc(x / y); }
float4 TruncatedMod(float4 x, float4 y) { return x - y * trunc(x / y); }

float3 SafeNormalizeCommon(float3 value, float3 fallback)
{
    float lengthSquared = dot(value, value);
    return lengthSquared > 1e-12f ? value * rsqrt(lengthSquared) : fallback;
}

// Included before the branches because the flattener expands each file once, without evaluating #if.
#include "../../shader/hlsl/noise.hlsl"
#include "../../shader/hlsl/MaterialGraphTerrain.hlsli"
#if MODE == 0
static const float4x4 View = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 3, 1);
static const float4x4 Projection = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
static int ProgramRow = 0;
static float GraphTime = 0;
float4 LoadProgram(int3 at) { return Programs[at.x + ProgramRow * 1024]; }
float3 SurfaceViewDirectionCommon(float3 worldPosition, float3 cameraPosition) { return float3(0, 0, -1); }
#define MG_VM_STANDALONE
#define MG_VM_PROGRAM_TEXTURE Unused
#define MG_VM_ROW 0
#define MG_VM_TIME_OVERRIDE GraphTime
#include "../../shader/hlsl/MaterialGraphVM.hlsli"
#else
#include "generated_nodes.hlsl"
#endif

[numthreads(64, 1, 1)] void main(uint3 id : SV_DispatchThreadID)
{
    const uint graph = id.y, index = id.x;
    if (index >= PointCount) return;
    const Point p = Points[index];
#if MODE == 0
    ProgramRow = (int)graph;
    GraphTime = p.PositionTime.w;
    MaterialGraphVmInput input;
    input.FaceSign = 1;
    input.DepthSeparation = 1e20f;
    input.MatterProperties = 0;
    input.WorldPos = p.PositionTime.xyz;
    input.Normal = p.NormalPad.xyz;
    input.CameraPos = p.PositionTime.xyz + float3(0, 0, -3);
    input.UV = p.UV.xy;
    input.VertexColor = 1;
    input.ObjectToWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    input.BoundsCenter = 0;
    input.BoundsExtents = 1;
    input.InstanceRandom = 0.5f;
    input.PixelPos = floor(p.UV.xy * 64);
    Results[graph * PointCount + index] = EvaluateMaterialGraphVm(1u, input, GraphSampler).BaseColor;
#else
    MaterialGraphContext context = (MaterialGraphContext)0;
    context.UV = p.UV.xy;
    context.WorldPosition = p.PositionTime.xyz;
    context.WorldNormal = p.NormalPad.xyz;
    context.CameraVector = float3(0, 0, -1);
    context.Time = p.PositionTime.w;
    context.Tangent = float3(1, 0, 0);
    context.Bitangent = float3(0, -1, 0);
    context.FaceSign = 1;
    Results[graph * PointCount + index] = EvaluateGenerated(graph, context);
#endif
}
