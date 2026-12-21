// =====================================================================================================
// マテリアルグラフの GPU 評価（エディター用）
//  ・ノードプレビュー（平面 / 球）と Material Output のプレビュー（簡易 PBR）
//  ・テクスチャへのベイク（Base Color / Normal / Metallic Roughness / AO / Emissive / Height）
//  ・Convert To Texture / Convert To Solid の「作成」（ノード単体を UV 0〜1 で焼く）
//  ・発光の動的ベイク（モード 5）：カメラ距離 / 時刻で変わる Emissive を、オブジェクトごとに毎フレーム焼く。
//    GI / 反射 / Lumen のサーフェスキャッシュが読む発光テクスチャ（RayReflectionsCS の SampleEmission）になる
// エンジンの描画と同じ命令列（MaterialGraphVM.hlsli）を使うので、プレビュー・ベイク・シーンの結果が一致する。
// 実行時に DXC でコンパイルする（MaterialGraphGpu / materialgraphshader.cpp）。vcxproj への登録は不要
// =====================================================================================================

// ルート定数（materialgraphshader.cpp の GpuConstants と同じ並び）
cbuffer GraphGpuConstants : register(b0)
{
    uint g_Mode;        // 0 ノード（平面）, 1 ノード（球）, 2 Material Output（球）, 3 ベイク, 4 ノードを焼く,
                        // 5 発光の動的ベイク, 6 不透明度マスクの動的ベイク（DXR の影レイ用）
    uint g_ProgramRow;  // プログラム表の行
    uint g_CellX;       // 出力先の左上（プレビューの表）
    uint g_CellY;
    uint g_Resolution;  // 出力の一辺
    float g_Time;
    uint g_Flags;       // 0〜2：bit0 色（sRGB 表示）, bit1 法線（*0.5+0.5）, bit4-6 成分数
                        // 3：bit0-1 アルファ（0 Base Color / 1 Opacity / 2 Opacity Mask）, bit2 旧グラフの色の法線
                        // 4：0 Color / 1 Normal / 2 Linear
    uint g_BakeMask;    // 3：焼くスロット（bit = MaterialTextureSlot）
    float g_Clip;       // 2：Opacity Mask のクリップ値
    uint g_OutputPins;  // 2：bit0 Normal, bit1 Opacity Mask, bit2 Transmission, bit3 Opacity が繋がっている
    float g_Yaw;
    float g_Pitch;
    float3 g_ViewCamera;   // 5：実カメラのワールド座標（Camera Position ノード）
    float g_ViewDistance;  // 5：カメラからオブジェクトまでの距離（Camera Distance / Distance Fade）
    float g_ViewDepth;     // 5：オブジェクトのビュー深度（Pixel Depth）
    float3 g_ViewPadding;
};

Texture2D<float4> GraphPrograms : register(t0);
RWTexture2D<float4> PreviewOutput : register(u0);       // 0〜2（RGBA8）
RWTexture2DArray<float4> BakeOutput : register(u1);     // 3〜4（RGBA32F、スライス = スロット）
SamplerState g_GraphSampler : register(s0);

// ---- MaterialGraphVM.hlsli が使う共通関数 / 定数（common.hlsl を使わない最小構成）
// プレビュー / ベイクのカメラ：正投影で -Z から +Z を見る（視線 = (0,0,-1)、奥行き = z + 3）
static const float4x4 View = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 3, 1);
static const float4x4 Projection = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);

float3 SafeNormalizeCommon(float3 value, float3 fallback)
{
    float lengthSquared = dot(value, value);
    return lengthSquared > 1e-12f ? value * rsqrt(lengthSquared) : fallback;
}

float3 SurfaceViewDirectionCommon(float3 worldPosition, float3 cameraPosition)
{
    return float3(0, 0, -1);
}

// The editor compute root signature binds a texture table in space1. It does
// not provide the per-material constants used by the scene's bindless path.
#ifdef RP_BINDLESS
#undef RP_BINDLESS
#endif
#define RP_BINDLESS 0
#include "MaterialTextureHeap.hlsli"
#include "noise.hlsl"

// モード 5 だけ、視点に関わる入力を実カメラとオブジェクトの関係に置き換える（0〜4 は従来どおり）
// （MaterialGraphVmInput はこの後の include で定義されるので、成分で受け取る）
float StandaloneCameraDistance(float3 worldPos, float3 cameraPos)
{
    return g_Mode == 5u ? g_ViewDistance : length(worldPos - cameraPos);
}

float StandalonePixelDepth(float3 worldPos)
{
    return g_Mode == 5u ? g_ViewDepth : mul(float4(worldPos, 1), View).z;
}

#define MG_VM_CAMERA_DISTANCE(input) StandaloneCameraDistance((input).WorldPos, (input).CameraPos)
#define MG_VM_PIXEL_DEPTH(input) StandalonePixelDepth((input).WorldPos)
#define MG_VM_STANDALONE
#define MG_VM_PROGRAM_TEXTURE GraphPrograms
#define MG_VM_ROW ((int)g_ProgramRow)
#define MG_VM_TIME_OVERRIDE g_Time
#include "MaterialGraphVM.hlsli"

static const float kPi = 3.14159265f;

float3 LinearToSrgb(float3 v)
{
    v = saturate(v);
    return lerp(v * 12.92f, 1.055f * pow(v, 1.0f / 2.4f) - 0.055f, step(0.0031308f, v));
}

struct PreviewPoint
{
    MaterialGraphVmInput Input;
    float3 Tangent;
    float3 Bitangent;
    bool Valid;
};

MaterialGraphVmInput MakeInput(float3 position, float3 normal, float2 uv, float2 pixel)
{
    MaterialGraphVmInput input;
    input.FaceSign = 1;
    input.DepthSeparation = 1e20f;
    input.MatterProperties = 0;
    input.WorldPos = position;
    input.Normal = normal;
    input.CameraPos = position + float3(0, 0, -3);
    input.UV = uv;
    input.VertexColor = float4(1, 1, 1, 1);
    // プレビュー / ベイクにはオブジェクトが無い：原点 0・スケール 1・範囲 -1〜1・乱数 0.5（CPU 評価と同じ）
    input.ObjectToWorld = float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1);
    input.BoundsCenter = float3(0, 0, 0);
    input.BoundsExtents = float3(1, 1, 1);
    input.InstanceRandom = 0.5f;
    input.PixelPos = pixel;
    return input;
}

// CPU の PlaneContext と同じ
PreviewPoint PlanePoint(uint2 p, uint resolution)
{
    PreviewPoint result;
    float2 uv = (float2(p) + 0.5f) / resolution;
    result.Input = MakeInput(float3(uv.x * 2 - 1, 1 - uv.y * 2, 0), float3(0, 0, -1), uv, float2(p));
    result.Tangent = float3(1, 0, 0);
    result.Bitangent = float3(0, -1, 0);
    result.Valid = true;
    return result;
}

// CPU の SphereContext と同じ（カメラは -Z 側から +Z を見る）
PreviewPoint SpherePoint(uint2 p, uint resolution)
{
    PreviewPoint result = (PreviewPoint)0;
    float px = (p.x + 0.5f) / resolution * 2 - 1;
    float py = 1 - (p.y + 0.5f) / resolution * 2;
    float r2 = px * px + py * py;
    result.Valid = r2 <= 1.0f;
    float3 n = float3(px, py, -sqrt(saturate(1 - r2)));
    float sp = 0.0f;
    float cp = 1.0f;
    sincos(-g_Pitch, sp, cp);
    float oy = n.y * cp - n.z * sp;
    float oz1 = n.y * sp + n.z * cp;
    float sy = 0.0f;
    float cy = 1.0f;
    sincos(-g_Yaw, sy, cy);
    float ox = n.x * cy + oz1 * sy;
    float oz = -n.x * sy + oz1 * cy;
    float2 uv = float2(atan2(ox, -oz) / (2 * kPi) + 0.5f, acos(clamp(oy, -1.0f, 1.0f)) / kPi);
    result.Input = MakeInput(n, n, uv, float2(p));
    float3 t = float3(-n.z, 0, n.x);
    float tl = length(t.xz);
    t = tl > 1e-4f ? t / tl : float3(1, 0, 0);
    result.Tangent = t;
    result.Bitangent = cross(n, t);
    return result;
}

// ---- ノードプレビュー（CPU の PackValue と同じ表示）
float4 EncodeNode(float4 v)
{
    uint dims = (g_Flags >> 4u) & 7u;
    if ((g_Flags & 2u) != 0u)
    {
        v.xyz = v.xyz * 0.5f + 0.5f;
    }
    float3 c = dims <= 1u ? v.xxx : (dims == 2u ? float3(v.xy, 0) : v.xyz);
    c = (g_Flags & 1u) != 0u ? LinearToSrgb(c) : saturate(c);
    return float4(c, 1);
}

#include "PbrMicrofacet.hlsli"
// ---- Material Output のプレビュー（シーンと共通の GGX / Smith。POM は省略）
float4 ShadeOutput(MaterialGraphVmOutput graph, PreviewPoint pt, uint2 p)
{
    float3 n = pt.Input.Normal;
    if ((g_OutputPins & 1u) != 0u)
    {
        float3 tn = graph.Normal;
        tn.xy *= max(graph.NormalIntensity, 0.0f);
        float3 world = pt.Tangent * tn.x + pt.Bitangent * tn.y + n * tn.z;
        n = SafeNormalizeCommon(world, n);
    }
    float3 baseColor = saturate(graph.BaseColor.rgb);
    float metallic = saturate(graph.Metallic);
    float roughness = clamp(graph.Roughness, 0.04f, 1.0f);
    float opacity = saturate(graph.Opacity);
    float ao = saturate(graph.AO);
    if ((g_OutputPins & 2u) != 0u && graph.OpacityMask < g_Clip)
    {
        return float4(0, 0, 0, 0);
    }
    float transmission = (g_OutputPins & 4u) != 0u ? saturate(graph.Transmission) : 0.0f;
    float3 v = float3(0, 0, -1);
    float3 l = normalize(float3(-0.45f, 0.65f, -0.6f));
    float3 h = normalize(l + v);
    float nDotL = saturate(dot(n, l));
    float nDotV = saturate(dot(n, v));
    float nDotH = saturate(dot(n, h));
    float vDotH = saturate(dot(v, h));
    float a = roughness * roughness;
    float a2 = a * a;
    float d = PbrGgxDistribution(nDotH, a2);
    float visibility = PbrSmithVisibility(nDotV, nDotL, a2, PbrSmithRoot(nDotV, a2));
    float oneMinusVdh = 1.0f - vDotH;
    float oneMinusVdh2 = oneMinusVdh * oneMinusVdh;
    float fresnelWeight = oneMinusVdh2 * oneMinusVdh2 * oneMinusVdh;
    float oneMinusNdv = 1.0f - nDotV;
    float oneMinusNdv2 = oneMinusNdv * oneMinusNdv;
    float ambientWeight = oneMinusNdv2 * oneMinusNdv2 * oneMinusNdv;
    float sky = n.y * 0.5f + 0.5f;
    float3 f0 = lerp(0.04f.xxx, baseColor, metallic);
    float3 f = f0 + (1 - f0) * fresnelWeight;
    float3 specular = d * f * visibility;
    float3 diffuse = (1 - f) * baseColor * (1 - metallic) * (1 - transmission) / kPi;
    float3 ambientColor = float3(0.22f, 0.22f, 0.30f) * sky + 0.06f * (1 - sky);
    float3 environmentF = f0 + (1 - f0) * ambientWeight;
    float3 ambient = ambientColor * ao * (baseColor * (1 - metallic) * (1 - transmission) * (1 - environmentF)
                                         + environmentF * (1 - roughness * 0.7f));
    float3 color = (diffuse + specular) * nDotL * 3 + ambient + max(graph.Emissive, 0.0f);
    uint cell = max(g_Resolution / 8u, 1u);
    float background = (((p.x / cell) + (p.y / cell)) & 1u) != 0u ? 0.18f : 0.06f;
    color += background * baseColor * transmission * (1 - metallic) * (1 - environmentF);
    color = color / (1 + color);
    if (opacity < 0.999f)
    {
        color = color * opacity + background * (1 - opacity);
    }
    return float4(LinearToSrgb(color), 1);
}

#ifdef MG_CUSTOM_SOURCE
static bool MG_CustomDiscarded = false;
void MG_CustomClip(float x) { MG_CustomDiscarded = MG_CustomDiscarded || x < 0; }
void MG_CustomClip(float2 x) { MG_CustomDiscarded = MG_CustomDiscarded || any(x < 0); }
void MG_CustomClip(float3 x) { MG_CustomDiscarded = MG_CustomDiscarded || any(x < 0); }
void MG_CustomClip(float4 x) { MG_CustomDiscarded = MG_CustomDiscarded || any(x < 0); }
#ifdef MG_CUSTOM_PIXEL_DISCARD
#define clip(x) MG_CustomClip(x)
#define discard MG_CustomClip(-1.0)
#endif
#include MG_CUSTOM_SOURCE
#ifdef MG_CUSTOM_PIXEL_DISCARD
#undef clip
#undef discard
#endif
#endif

MaterialGraphVmOutput EvaluateEditorGraph(PreviewPoint samplePoint)
{
#ifndef MG_CUSTOM_SOURCE
    return EvaluateMaterialGraphVm(1u, samplePoint.Input, g_GraphSampler);
#else
    MaterialGraphContext context = (MaterialGraphContext)0;
    context.UV = samplePoint.Input.UV;
    context.WorldPosition = samplePoint.Input.WorldPos;
    context.WorldNormal = samplePoint.Input.Normal;
    context.CameraVector = SafeNormalizeCommon(samplePoint.Input.CameraPos - samplePoint.Input.WorldPos, float3(0, 0, -1));
    context.Tangent = samplePoint.Tangent;
    context.Bitangent = samplePoint.Bitangent;
    context.Time = g_Time;
    context.FaceSign = samplePoint.Input.FaceSign;
    MaterialGraphVmOutput result = (MaterialGraphVmOutput)0;
    result.Active = true;
#ifdef MG_CUSTOM_MATERIAL
    GeneratedMaterial value = EvaluateMaterialGraph(context, g_GraphSampler);
    result.BaseColor = value.BaseColor;
    result.Metallic = value.Metallic;
    result.Roughness = value.Roughness;
    result.Normal = value.Normal;
    result.Emissive = value.Emissive;
    result.Opacity = value.Opacity;
    result.OpacityMask = value.OpacityMask;
    result.AO = value.AO;
    result.Height = value.Height;
    result.NormalIntensity = value.NormalIntensity;
    result.Transmission = value.Transmission;
    if (MG_CustomDiscarded)
    {
        result.BaseColor.a = 0;
        result.Opacity = 0;
        result.OpacityMask = 0;
    }
#else
    result.BaseColor = EvaluateMaterialNode(context, g_GraphSampler);
#endif
    return result;
#endif
}

// One surfel per sign-changing cell. No distance-bound assumption is made.
groupshared float FieldCorners[125];
void ExtractFieldSplat(uint2 p, uint2 group, uint lane)
{
    uint columns = g_Flags - 3u;
    uint layers = g_BakeMask - 3u;
    uint tile = group.x + group.y * ((g_Resolution + 7u) / 8u);
    uint slot = tile * 64u + lane;
    p = uint2(slot % g_Resolution, slot / g_Resolution);
    if (p.y < g_Resolution)
    {
        BakeOutput[uint3(p, 0)] = 0;
        BakeOutput[uint3(p, 1)] = 0;
    }
    uint3 cells = uint3(columns, layers, columns);
    uint3 tiles = (cells + 3u) / 4u;
    if (tile >= tiles.x * tiles.y * tiles.z)
        return;
    float3 bounds = g_ViewCamera;
    float3 stepSize = float3(bounds.x / columns, (bounds.y + bounds.z) / layers, bounds.x / columns);
    // A 4x4x4 block shares a 5x5x5 lattice. Keep edge lanes active until sync.
    uint3 start = 4u * uint3(tile % tiles.x, (tile / tiles.x) % tiles.y, tile / (tiles.x * tiles.y));
    float3 extent = float3(bounds.x * 0.5f, bounds.z, bounds.x * 0.5f);
    PreviewPoint pt = PlanePoint(p, g_Resolution);
    pt.Bitangent = float3(0, 0, 1);
    for (uint j = lane; j < 125u; j += 64u)
    {
        uint3 grid = min(start + uint3(j % 5u, (j / 5u) % 5u, j / 25u), cells);
        float3 position = float3(grid) * stepSize - extent;
        pt.Input = MakeInput(position, float3(0, 1, 0), position.xz / bounds.x + 0.5f, float2(grid.xz));
        FieldCorners[j] = EvaluateEditorGraph(pt).BaseColor.x;
    }
    GroupMemoryBarrierWithGroupSync();
    uint3 local = uint3(lane % 4u, (lane / 4u) % 4u, lane / 16u);
    if (any(start + local >= cells) || p.y >= g_Resolution) return;
    float3 origin = float3(start + local) * stepSize - extent;
    float values[8];
    float3 gradient = 0;
    uint mask = 0;
    [loop]
    for (uint corner = 0; corner < 8; ++corner)
    {
        float3 offset = float3(corner & 1u, (corner >> 1u) & 1u, corner >> 2u);
        uint3 coord = local + uint3(offset);
        float value = FieldCorners[coord.x + coord.y * 5u + coord.z * 25u];
        if (!isfinite(value)) return;
        values[corner] = value;
        gradient += (offset * 2 - 1) * value;
        if (value < 0) mask |= 1u << corner;
    }
    if (mask == 0 || mask == 255) return;
    float3 sum = 0;
    float count = 0;
    [unroll]
    for (uint a = 0; a < 8; ++a)
    {
        [unroll]
        for (uint axis = 0; axis < 3; ++axis)
        {
            uint b = a | (1u << axis);
            if ((values[a] < 0) == (values[b] < 0)) continue;
            float3 crossing = float3(a & 1u, (a >> 1u) & 1u, a >> 2u);
            crossing[axis] = values[a] / (values[a] - values[b]);
            sum += crossing;
            count += 1;
        }
    }
    gradient /= stepSize;
    if (dot(gradient, gradient) < 1e-18f) return;
    float radius = 0.6f * max(stepSize.x, stepSize.y);
    BakeOutput[uint3(p, 0)] = float4(origin + stepSize * (sum / count), radius);
    BakeOutput[uint3(p, 1)] = float4(normalize(gradient), 1);
}

// One exact 24-bit integer per float channel. XY and depth/sigma use 12 bits each.
float3 SplatBytes(uint word)
{
    return float3(word & 255u, (word >> 8u) & 255u, word >> 16u) / 255.0f;
}

float4 RenderFieldSplats(uint2 pixel)
{
    float2 uv = (float2(pixel) + 0.5f) / g_Resolution;
    uv.y = 1.0f - uv.y;
    float3 color = 0;
    float remaining = 1;
    float nearest = 2;
    [loop]
    for (uint i = 0; i < g_Flags; ++i)
    {
        uint4 data = uint4(GraphPrograms.Load(int3(i, g_ProgramRow, 0)));
        float2 delta = uv - float2(data.x & 4095u, data.x >> 12u) / 4095.0f;
        float sigma = max(float(data.y >> 12u) / 4095.0f, 0.5f / g_Resolution);
        float r2 = dot(delta, delta) / (sigma * sigma);
        if (r2 > 9) continue;
        float3 n = normalize(SplatBytes(data.z) * 2 - 1);
        // Project an oblate Gaussian with thickness 0.15 sigma onto the view plane.
        float projection = dot(delta, n.xy) / sigma;
        r2 += 0.9775f * projection * projection / (0.0225f + 0.9775f * n.z * n.z);
        if (r2 > 9) continue;
        float3 lit = SplatBytes(data.w) * (0.24f + 0.76f * saturate(dot(n, float3(-0.36f, 0.8f, -0.48f))));
        if (g_OutputPins != 0)
        {
            if (r2 > 4 || abs(n.z) < 0.01f) continue;
            float depth = (data.y & 4095u) / 4095.0f - dot(delta, n.xy) / n.z;
            if (depth < nearest)
            {
                nearest = depth;
                color = lit;
                remaining = 0;
            }
        }
        else
        {
            float alpha = 0.95f * exp(-0.5f * r2);
            color += remaining * alpha * lit;
            remaining *= 1 - alpha;
            if (remaining < 0.001f) break;
        }
    }
    return float4(pow(saturate(color + remaining * float3(0.018f, 0.024f, 0.032f)), 1.0f/2.2f), 1);
}

[numthreads(8, 8, 1)]
void main(uint3 id : SV_DispatchThreadID, uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    if (g_Mode == 9u)
    {
        ExtractFieldSplat(id.xy, group.xy, lane);
        return;
    }
    if (id.x >= g_Resolution || id.y >= g_Resolution)
    {
        return;
    }
    uint2 p = id.xy;
    if (g_Mode == 10u)
    {
        PreviewOutput[uint2(g_CellX, g_CellY) + p] = RenderFieldSplats(p);
        return;
    }
    if (g_Mode <= 2u)
    {
        PreviewPoint pt;
        if (g_Mode == 0u)
        {
            pt = PlanePoint(p, g_Resolution);
        }
        else
        {
            pt = SpherePoint(p, g_Resolution);
        }
        float4 color = float4(0, 0, 0, 0);
        if (pt.Valid)
        {
            MaterialGraphVmOutput graph = EvaluateEditorGraph(pt);
            color = g_Mode == 2u ? ShadeOutput(graph, pt, p) : EncodeNode(graph.BaseColor);
#ifdef MG_CUSTOM_SOURCE
            if (MG_CustomDiscarded)
            {
                color = 0;
            }
#endif
        }
        PreviewOutput[uint2(g_CellX, g_CellY) + p] = color;
        return;
    }

    // ---- ベイク：CPU の MaterialGraphBake::Evaluate と同じ（UV 0〜1、正面から見た値）
    PreviewPoint pt = PlanePoint(p, g_Resolution);
    if (g_Mode == 8u)
    {
        // Match WriteCaveTerrain's X-major lattice including the one-cell apron.
        uint side = g_Flags;
        uint rows = g_BakeMask;
        uint index = p.x + p.y * g_Resolution;
        if (index >= side * side * rows)
        {
            BakeOutput[uint3(p, 0)] = 0;
            return;
        }
        float3 cell = float3(index % side, (index / side) % rows, index / (side * rows)) - 1.0f;
        float3 bounds = g_ViewCamera;
        float2 uv = cell.xz / float(side - 3u);
        float2 xz = (uv - 0.5f) * bounds.x;
        float y = cell.y * ((bounds.y + bounds.z) / float(rows - 3u)) - bounds.z;
        pt.Input = MakeInput(float3(xz.x, y, xz.y), float3(0, 1, 0), uv, float2(p));
        pt.Bitangent = float3(0, 0, 1);
        // Keep signed float values. The ordinary node bake clamps to the texture range.
        BakeOutput[uint3(p, 0)] = EvaluateEditorGraph(pt).BaseColor;
        return;
    }
    if (g_Mode == 5u)
    {
        // 発光の動的ベイク：模様（UV / 位置）は通常のベイクと同じ点で評価し、
        // カメラ位置・距離・深度・時刻だけを実際の値にする。正規化せず HDR のまま書く（RGBA16F）
        pt.Input.CameraPos = g_ViewCamera;
        MaterialGraphVmOutput dynamicGraph = EvaluateEditorGraph(pt);
        float3 e = dynamicGraph.Emissive;
        e = float3(isfinite(e.x) ? max(e.x, 0) : 0, isfinite(e.y) ? max(e.y, 0) : 0, isfinite(e.z) ? max(e.z, 0) : 0);
        BakeOutput[uint3(p, 0)] = float4(min(e, 65504.0f), 1);
        return;
    }
    if (g_Mode == 6u)
    {
        // 不透明度マスクの動的ベイク（DXR の影レイ用）：通常のベイクと同じ点で、時刻だけ実際の値にする。
        // 影レイは BaseColor × テクスチャのアルファをしきい値と比べるので、rgb は 1、a にマスクを書く。
        // マスクの選び方は ShadowMapPS（ラスターの影）と同じ
        MaterialGraphVmOutput maskGraph = EvaluateEditorGraph(pt);
        float mask = 1.0f;
        if (maskGraph.Out1.z >= 0)
        {
            mask = maskGraph.OpacityMask;
        }
        else if (maskGraph.Out0.x >= 0)
        {
            mask = maskGraph.BaseColor.a;
        }
        if (!isfinite(mask))
        {
            mask = 1.0f;
        }
        BakeOutput[uint3(p, 0)] = float4(1, 1, 1, saturate(mask));
        return;
    }
    MaterialGraphVmOutput graph = EvaluateEditorGraph(pt);
    if (g_Mode == 7u)
    {
        BakeOutput[uint3(p, 0)] = graph.BaseColor;
        BakeOutput[uint3(p, 1)] = float4(graph.Normal, graph.AO);
        BakeOutput[uint3(p, 2)] = float4(graph.Metallic, graph.Roughness, graph.Opacity, graph.OpacityMask);
        BakeOutput[uint3(p, 3)] = float4(graph.Emissive, 0);
        return;
    }
    if (g_Mode == 4u)
    {
        float4 value = graph.BaseColor; // Expand 済みではない：成分数で揃える
        uint dims = (g_BakeMask >> 4u) & 7u;
        value = dims <= 1u ? float4(value.xxx, 1) : float4(value.x, value.y, dims > 2u ? value.z : 0.0f, dims > 3u ? value.w : 1.0f);
        if ((g_Flags & 3u) == 1u)
        {
            value = float4(value.xyz * 0.5f + 0.5f, 1);
        }
        BakeOutput[uint3(p, 0)] = saturate(value);
        return;
    }
    // 0 Base Color
    if ((g_BakeMask & 1u) != 0u)
    {
        float4 color = graph.BaseColor;
        float alpha = saturate(color.a);
        uint alphaSource = g_Flags & 3u;
        if (alphaSource == 1u)
        {
            alpha *= saturate(graph.Opacity);
        }
        else if (alphaSource == 2u)
        {
            alpha = saturate(graph.OpacityMask);
        }
        BakeOutput[uint3(p, 0)] = float4(saturate(color.rgb), alpha);
    }
    // 1 Normal
    if ((g_BakeMask & 2u) != 0u)
    {
        float3 n = graph.Normal;
        if ((g_Flags & 4u) != 0u)
        {
            n = LinearToSrgb(n) * 2 - 1; // 旧グラフの Color サンプラーの法線マップ
        }
        float lengthValue = length(n);
        n = lengthValue > 1e-6f && isfinite(lengthValue) ? n / lengthValue : float3(0, 0, 1);
        BakeOutput[uint3(p, 1)] = float4(n * 0.5f + 0.5f, 1);
    }
    // 2 Metallic Roughness
    if ((g_BakeMask & 4u) != 0u)
    {
        BakeOutput[uint3(p, 2)] = float4(saturate(graph.Metallic), saturate(graph.Roughness), 0, 1);
    }
    // 3 AO
    if ((g_BakeMask & 8u) != 0u)
    {
        float ao = saturate(graph.AO);
        BakeOutput[uint3(p, 3)] = float4(ao, ao, ao, 1);
    }
    // 4 Emissive（最大値での正規化は CPU 側で行う）
    if ((g_BakeMask & 16u) != 0u)
    {
        float3 e = graph.Emissive;
        e = float3(isfinite(e.x) ? max(e.x, 0) : 0, isfinite(e.y) ? max(e.y, 0) : 0, isfinite(e.z) ? max(e.z, 0) : 0);
        BakeOutput[uint3(p, 4)] = float4(e, 1);
    }
    // 5 Height
    if ((g_BakeMask & 32u) != 0u)
    {
        float h = saturate(graph.Height);
        BakeOutput[uint3(p, 5)] = float4(h, h, h, 1);
    }
}

