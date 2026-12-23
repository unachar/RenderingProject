#ifndef MATERIAL_GRAPH_VM_INCLUDED
#define MATERIAL_GRAPH_VM_INCLUDED
#include "MaterialGraphTerrain.hlsli"
// =====================================================================================================
// マテリアルグラフの描画時評価（GPU）
//  ・CPU 側（MaterialGraphVm::Compile / materialgraphcompiler.cpp）がグラフを小さな命令列にし、
//    R32G32B32A32_FLOAT の 1 行テクスチャ（マテリアルのテクスチャ表）へ置く
//  ・このファイルの EvaluateMaterialGraphVm がそれを画素ごとに解釈する。3D 位置で評価するので、
//    ソリッドテクスチャ / ノイズが UV の継ぎ目や伸びに影響されない
//  ・フォワード / ディファード / GPU 駆動 / Visibility 解決のどの経路でも同じ関数を使う
//  ・グラフを編集しても再コンパイル不要（命令列とパラメーターを書き換えるだけ）
// 命令：(opcode, 出力レジスタ, 命令のテクセル数, 引数テクセル数) + 引数（レジスタ番号を 4 個ずつ）+ 即値
// レジスタ：float4。スカラーは全成分に同じ値が入っている（そのまま成分ごとの演算に使える）
// 呼び出し側の前提：MaterialSurface.hlsli（LoadMaterialTexture / AssetMaterialParameters）と
// ProceduralTexture.hlsli（TextureNoise）が先に include されていること
// =====================================================================================================

// スタンドアロン（MaterialGraphGpuCS：ノードプレビュー / ベイク）で使うときの差し替え
//  MG_VM_STANDALONE      … AssetMaterialParameters を使う関数を除き、テクスチャは常に SampleLevel で読む
//  MG_VM_PROGRAM_TEXTURE … プログラムを読むテクスチャ（既定はマテリアルのテクスチャ表）
//  MG_VM_ROW             … プログラムの行（既定 0）
//  MG_VM_TIME_OVERRIDE   … 時刻（既定はプログラムの [0].x）
//  MG_VM_CAMERA_DISTANCE(input) … Camera Distance / Distance Fade の距離（既定は |WorldPos - CameraPos|）
//  MG_VM_PIXEL_DEPTH(input)     … Pixel Depth（既定は View 行列での z）
//  ※ 発光の動的ベイク（MaterialGraphGpuCS のモード 5）が、オブジェクトと実カメラの関係を渡すのに使う
//  MG_VM_VIEW_MATRIX                          … ビュー行列（既定は common.hlsl の View）
//  MG_VM_CLIP_POSITION(worldPos)              … クリップ座標（既定は View → Projection）
//  MG_VM_VIEW_DIRECTION(worldPos, cameraPos)   … 視線方向（既定は SurfaceViewDirectionCommon）
//  ※ 反射の二次ヒット（RayReflectionsCS）は b0 の定数を持たないので、反射用のカメラに差し替える
#ifndef MG_VM_VIEW_MATRIX
#define MG_VM_VIEW_MATRIX View
#endif
#ifndef MG_VM_CLIP_POSITION
#define MG_VM_CLIP_POSITION(worldPos) mul(mul(float4((worldPos), 1), View), Projection)
#endif
#ifndef MG_VM_VIEW_DIRECTION
#define MG_VM_VIEW_DIRECTION(worldPos, cameraPos) SurfaceViewDirectionCommon(worldPos, cameraPos)
#endif
#ifndef MG_VM_ROW
#define MG_VM_ROW 0
#endif
#define MG_VM_REGS 24          // MaterialGraphVm::kMaxRegisters と一致させる
#define MG_VM_MAX_TEXELS 1024u // MaterialGraphVm::kMaxTexels
#include "NeuralMaterialFeatures.hlsli"
#define MG_VM_MAX_STEPS 512u

// opcode（materialgraphcompiler.cpp の Op と同じ番号）
#define MG_OP_CONST 1
#define MG_OP_INPUT 2
#define MG_OP_UNARY 3
#define MG_OP_BINARY 4
#define MG_OP_ARITH 5
#define MG_OP_COMPONENT 6
#define MG_OP_PROMOTE4 7
#define MG_OP_ZEROFILL 8
#define MG_OP_SWIZZLE 9
#define MG_OP_APPEND 10
#define MG_OP_DOT3 11
#define MG_OP_CROSS 12
#define MG_OP_LENGTH 13
#define MG_OP_DISTANCE3 14
#define MG_OP_NORMALIZE3 15
#define MG_OP_TEXCOORD 16
#define MG_OP_ROTATE2 17
#define MG_OP_DESATURATE 18
#define MG_OP_IF 19
#define MG_OP_SPHEREMASK 20
#define MG_OP_CHEAPCONTRAST 21
#define MG_OP_VALUENOISE 22
#define MG_OP_REMAP 23
#define MG_OP_POSTERIZE 24
#define MG_OP_HUESHIFT 25
#define MG_OP_BLEND 26
#define MG_OP_RADIALGRADIENT 27
#define MG_OP_NOISE 28
#define MG_OP_WORLEY 29
#define MG_OP_NOISECOMBINE 30
#define MG_OP_VORONOI 31
#define MG_OP_BLENDANGLE 32
#define MG_OP_FLATTEN 33
#define MG_OP_ROTATEAXIS 34
#define MG_OP_BLACKBODY 35
#define MG_OP_TEXSAMPLE 36
#define MG_OP_CONVERTHEIGHT 37
#define MG_OP_CONVERTNORMAL 38
#define MG_OP_SOLIDVOLUME 39
#define MG_OP_TRIPLANAR 40
#define MG_OP_THREERAMP 41
#define MG_OP_FRESNEL 42
#define MG_OP_COLORADJUST 43
#define MG_OP_SLOPEMASK 44
#define MG_OP_HEIGHTLERPALPHA 45
#define MG_OP_TRANSFORM 46
#define MG_OP_DITHER 47
#define MG_OP_EXPAND4 48
#define MG_OP_SOLIDSTOCHASTIC 49
#define MG_OP_ANTIALIASED_MASK 50
#define MG_OP_PARALLAX_UV 51
#define MG_OP_TERRAIN_EROSION 52
#define MG_OP_TERRAIN_CLIFF 53
#define MG_OP_TERRAIN_TEMPERATURE 54
#define MG_OP_TERRAIN_MOISTURE 55
#define MG_OP_TERRAIN_BIOME 56
#define MG_OP_TERRAIN_BIOME_COLOR 57
#define MG_OP_PROCEDURAL_UV_WARP 58
#define MG_OP_PROCEDURAL_CELL_EDGES 59
#define MG_OP_PROCEDURAL_ROCK_STRATA 60
#define MG_OP_FLOW_MAP 61
#define MG_OP_MOTE_TERRAIN 62
#define MG_OP_MOTE_STONE 63

struct MaterialGraphVmInput
{
    float3 WorldPos;
    float3 Normal; // ジオメトリの法線（ワールド、正規化済み）
    float3 CameraPos;
    float2 UV;
    float4 VertexColor;
    float4x4 ObjectToWorld; // オブジェクトの World 行列（行ベクトル：world = local * M）
    float3 BoundsCenter;    // ローカルの範囲
    float3 BoundsExtents;
    float InstanceRandom; // オブジェクトごとの 0〜1
    float FaceSign;
    float DepthSeparation; // World units to the opaque scene behind the fragment.
    float4 MatterProperties;
    float2 PixelPos;      // 画面上の画素位置（SV_Position.xy）
};

struct MaterialGraphVmOutput
{
    bool Active;
    int4 Out0; // 出力レジスタ：Base Color, Metallic, Roughness, Normal（-1 = 未接続）
    int4 Out1; // Emissive, Opacity, Opacity Mask, AO
    int4 Out2; // Height, Normal Intensity, Transmission, -1
    float4 BaseColor;
    float Metallic;
    float Roughness;
    float3 Normal; // 接空間
    float3 Emissive;
    float Opacity;
    float OpacityMask;
    float AO;
    float Height;
    float NormalIntensity;
    float Transmission;
};

#ifndef MG_VM_STANDALONE
// マテリアルのテクスチャ表にあるプログラムの番号 + 1（0 = 描画時評価なし）。AssetTextures.w の bit 16-25
uint MaterialGraphProgramSlot(AssetMaterialParameters material)
{
#ifdef MG_GRAPH_DISABLED
    return 0u; // グラフの無いマテリアル専用の PS（VirtualGeometryPlainPS）：VM の評価をコンパイル時に消す
#else
    return material.Surface.z > 0.5f ? ((material.Textures.w >> 16u) & 1023u) : 0u;
#endif
}
#endif

// オブジェクト空間の位置（world = local * M。M の行 0〜2 が軸、行 3 が平行移動）
float3 MaterialGraphObjectPosition(float3 worldPos, float4x4 world)
{
    const float3 r0 = world[0].xyz;
    const float3 r1 = world[1].xyz;
    const float3 r2 = world[2].xyz;
    const float3 delta = worldPos - world[3].xyz;
    const float3 cross12 = cross(r1, r2);
    const float determinant = dot(r0, cross12);
    if (abs(determinant) < 1e-12f)
    {
        return worldPos;
    }
    return float3(dot(delta, cross12), dot(delta, cross(r2, r0)), dot(delta, cross(r0, r1))) * rcp(determinant);
}

// ---------------------------------------------------------------------------- オブジェクト情報
// オブジェクトごとの乱数（PCG ハッシュ）
float MaterialGraphInstanceRandom(uint seed)
{
    uint state = seed * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    word = (word >> 22u) ^ word;
    return (word & 0xFFFFFFu) / 16777216.0f;
}

// 範囲（Extents が 0 = 不明）が無いときは -1〜1、種が無いときはオブジェクトの位置から乱数を作る
void MaterialGraphSetObject(inout MaterialGraphVmInput input, float4x4 world, float3 center, float3 extents, uint seed,
                            bool hasSeed)
{
    input.ObjectToWorld = world;
    bool valid = any(extents > 0.0f);
    input.BoundsCenter = valid ? center : float3(0, 0, 0);
    input.BoundsExtents = valid ? max(extents, 1e-5f) : float3(1, 1, 1);
    if (!hasSeed)
    {
        uint3 bits = asuint(world[3].xyz);
        seed = bits.x ^ (bits.y * 0x9E3779B9u) ^ (bits.z * 0x85EBCA6Bu);
    }
    input.InstanceRandom = MaterialGraphInstanceRandom(seed);
    input.MatterProperties = 0;
}

// ---------------------------------------------------------------------------- ヘルパー（グラフのノードと同じ式）
// 0 での割り算や負の数の累乗を有限の値にする。NaN は黒点やブルームの破綻になる。
// CPU（MaterialGraphMath::Binary）と生成 HLSL（MG_Safe*）と同じ結果。ベクトルの条件演算子は HLSL 2021 で使えない
float4 MGVM_SafeDivide(float4 a, float4 b)
{
    const float4 valid = step(1e-8f, abs(b));
    return valid * a / (b + (1.0f - valid));
}

float4 MGVM_SafeFmod(float4 a, float4 b)
{
    const float4 valid = abs(sign(b));
    return valid * fmod(a, b + (1.0f - valid));
}

float4 MGVM_SafeAtan2(float4 y, float4 x)
{
    const float4 valid = max(abs(sign(y)), abs(sign(x)));
    return atan2(y, x + (1.0f - valid));
}

float4 MGVM_SafePow(float4 x, float4 y)
{
    const float4 whole = round(y);
    const float4 isWhole = 1.0f - abs(sign(y - whole));
    const float4 odd = 2.0f * frac(abs(whole) * 0.5f);
    const float4 nonzero = abs(sign(x));
    const float4 magnitude = nonzero * pow(abs(x) + (1.0f - nonzero), y) + (1.0f - nonzero) * (1.0f - abs(sign(y)));
    return magnitude * lerp(1.0f, isWhole * (1.0f - 2.0f * odd), saturate(-sign(x)));
}

float MGVM_Hash(float3 p)
{
    p = frac(p * 0.3183099f + 0.1f) * 17.0f;
    return frac(p.x * p.y * p.z * (p.x + p.y + p.z));
}

float MGVM_ValueNoise(float3 x)
{
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(lerp(MGVM_Hash(i), MGVM_Hash(i + float3(1, 0, 0)), f.x),
                     lerp(MGVM_Hash(i + float3(0, 1, 0)), MGVM_Hash(i + float3(1, 1, 0)), f.x), f.y),
                lerp(lerp(MGVM_Hash(i + float3(0, 0, 1)), MGVM_Hash(i + float3(1, 0, 1)), f.x),
                     lerp(MGVM_Hash(i + float3(0, 1, 1)), MGVM_Hash(i + float3(1, 1, 1)), f.x), f.y),
                f.z);
}

float3 MGVM_Blend(int mode, float3 a, float3 b)
{
    // Evaluate only the active blend formula instead of computing expensive sqrt/div paths upfront.
    switch (mode)
    {
        case 1:
            return a * b;
        case 2:
            return 1.0f - (1.0f - a) * (1.0f - b);
        case 3:
            return lerp(2.0f * a * b, 1.0f - 2.0f * (1.0f - a) * (1.0f - b), step(0.5f, a));
        case 4:
            return lerp(2.0f * a * b + a * a * (1.0f - 2.0f * b),
                        sqrt(max(a, 0.0f)) * (2.0f * b - 1.0f) + 2.0f * a * (1.0f - b), step(0.5f, b));
        case 5:
            return lerp(2.0f * a * b, 1.0f - 2.0f * (1.0f - a) * (1.0f - b), step(0.5f, b));
        case 6:
            return min(a * rcp(max(1.0f - b, 1e-5f)), 1.0f);
        case 7:
            return 1.0f - min((1.0f - a) * rcp(max(b, 1e-5f)), 1.0f);
        case 8:
            return a + b;
        case 9:
            return a + b - 1.0f;
        case 10:
            return abs(a - b);
        case 11:
            return min(a, b);
        case 12:
            return max(a, b);
        case 13:
            return a - b;
        default:
            return b;
    }
}

float3 MGVM_HueShift(float3 c, float shift)
{
    float mx = max(c.r, max(c.g, c.b));
    float mn = min(c.r, min(c.g, c.b));
    float d = mx - mn;
    float h = 0;
    if (d > 1e-6f)
    {
        h = mx == c.r ? (c.g - c.b) / d : (mx == c.g ? 2 + (c.b - c.r) / d : 4 + (c.r - c.g) / d);
        h = frac(h / 6);
    }
    float3 hsv = float3(frac(h + shift), mx > 1e-6f ? d / mx : 0, mx);
    float3 k = frac(hsv.x + float3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f)) * 6;
    float3 p = saturate(abs(k - 3) - 1);
    return hsv.z * (1 + (p - 1) * hsv.y);
}

float MGVM_Voronoi(float2 uv, float jitter, bool cellValue)
{
    float2 c = floor(uv);
    float best = 1e9f;
    float value = 0;
    [unroll] for (int j = -1; j <= 1; ++j)
    {
        [unroll] for (int i = -1; i <= 1; ++i)
        {
            float2 g = c + float2(i, j);
            float2 p = g + 0.5f + (float2(MGVM_Hash(float3(g, 1.5f)), MGVM_Hash(float3(g, 2.5f))) - 0.5f) * jitter;
            float2 d = p - uv;
            float dd = dot(d, d);
            if (dd < best)
            {
                best = dd;
                value = MGVM_Hash(float3(g, 3.5f));
            }
        }
    }
    return cellValue ? value : sqrt(best);
}

float3 MGVM_BlackBody(float kelvin)
{
    float t = clamp(kelvin, 1000, 40000) / 100;
    float3 c;
    if (t <= 66)
    {
        c = float3(255, 99.4708025861f * log(t) - 161.1195681661f, t <= 19 ? 0 : 138.5177312231f * log(t - 10) - 305.0447927307f);
    }
    else
    {
        c = float3(329.698727446f * pow(t - 60, -0.1332047592f), 288.1221695283f * pow(t - 60, -0.0755148492f), 255);
    }
    c = saturate(c / 255);
    return lerp(pow((c + 0.055f) / 1.055f, 2.4f), c / 12.92f, step(c, 0.04045f));
}

float MGVM_NoiseCombine(int mode, float a, float b, float factor, bool clampResult)
{
    float result = a;
    if (mode == 0)
    {
        result = lerp(a, b, factor);
    }
    else if (mode == 9)
    {
        float t = saturate((b - a) / max(factor, 1e-4f) * 0.5f + 0.5f);
        t = t * t * (3 - 2 * t);
        result = lerp(a, b, t);
    }
    else
    {
        float op = a;
        if (mode == 1) op = a + b;
        else if (mode == 2) op = a - b;
        else if (mode == 3) op = a * b;
        else if (mode == 4) op = 1 - (1 - a) * (1 - b);
        else if (mode == 5) op = a < 0.5f ? 2 * a * b : 1 - 2 * (1 - a) * (1 - b);
        else if (mode == 6) op = min(a, b);
        else if (mode == 7) op = max(a, b);
        else if (mode == 8) op = abs(a - b);
        result = lerp(a, op, factor);
    }
    return clampResult ? saturate(result) : result;
}

// グラフ用のテクスチャ読み込み。Visibility 解決（コンピュート）は暗黙微分が無いので最上位ミップを読む
float4 MGVM_Sample(uint heap, float2 uv, SamplerState s)
{
#if defined(SHADER_VISIBILITY_RESOLVE) || defined(MG_VM_STANDALONE)
    return LoadMaterialTexture(heap).SampleLevel(s, uv, 0);
#else
    return SampleMaterialBiasCommon(LoadMaterialTexture(heap), s, uv);
#endif
}

float MGVM_ConvertHeight(float4 c, int channel, bool invert, float contrast, float bias)
{
    float v = channel == 1 ? (c.r + c.g + c.b) / 3 : channel == 2 ? c.r : channel == 3 ? c.g : channel == 4 ? c.b :
              channel == 5 ? c.a : channel == 6 ? max(c.r, max(c.g, c.b)) : dot(c.rgb, float3(0.2126f, 0.7152f, 0.0722f));
    v = saturate(v);
    v = invert ? 1 - v : v;
    return saturate((v - 0.5f) * contrast + 0.5f + bias);
}

float MGVM_ConvertTapTexture(Texture2D source, float2 uv, SamplerState s, int channel, bool invert, float contrast,
                             float bias)
{
    return MGVM_ConvertHeight(source.SampleLevel(s, uv, 0), channel, invert, contrast, bias);
}

float MGVM_ConvertTap(uint heap, float2 uv, SamplerState s, int channel, bool invert, float contrast, float bias)
{
    return MGVM_ConvertTapTexture(LoadMaterialTexture(heap), uv, s, channel, invert, contrast, bias);
}

float4 MGVM_UnpackNormal(float4 v)
{
    float3 n = v.xyz * 2 - 1;
    if (v.z <= 0)
    {
        n.z = sqrt(saturate(1 - dot(n.xy, n.xy)));
    }
    return float4(n, 1);
}

uint MGVM_Seed(float lo, float hi)
{
    return (uint)lo | ((uint)hi << 16u);
}

// ---- ヘックス タイル（Heitz & Neyret 2018）。MaterialGraphMath::HexGrid と同じ格子 / 重み
uint MGVM_TileHash(int2 v, uint seed)
{
    return TextureNoise::Hash(seed ^ TextureNoise::Hash((uint)v.x * 0x8da6b343u ^ TextureNoise::Hash((uint)v.y * 0xd8163841u)));
}

// タイルごとにランダムな位置 / 回転でずらした 3 枚を混ぜる → 拡大しても同じ模様が並ばない
float4 MGVM_HexSampleGrad(Texture2D source, float2 uv, float2 dx, float2 dy, SamplerState s, uint seed, float randomness)
{
    const float2 st = uv * 3.4641016f;
    const float2 k = float2(st.x, -0.57735027f * st.x + 1.15470054f * st.y);
    const int2 b = (int2)floor(k);
    float3 f = float3(frac(k), 0.0f);
    f.z = 1.0f - f.x - f.y;
    const float sg = f.z < 0.0f ? 1.0f : 0.0f;
    const float s2 = 2.0f * sg - 1.0f;
    const int i = (int)sg;
    float3 w = max(float3(-f.z * s2, sg - f.y * s2, sg - f.x * s2), 0.0f);
    w *= w;
    w *= w;
    w *= rcp(max(dot(w, 1.0f), 1e-6f));
    const int2 v[3] = {b + int2(i, i), b + int2(i, 1 - i), b + int2(1 - i, i)};
    float4 result = 0.0f;
    [unroll] for (int n = 0; n < 3; ++n)
    {
        const uint h = MGVM_TileHash(v[n], seed);
        const float angle = TextureNoise::Unit(TextureNoise::Hash(h ^ 0x68bc21ebu)) * 6.28318531f * randomness;
        float sn = 0.0f;
        float c = 1.0f;
        sincos(angle, sn, c);
        const float2x2 m = float2x2(c, -sn, sn, c);
        const float2 q = mul(m, uv) + float2(TextureNoise::Unit(h), TextureNoise::Unit(TextureNoise::Hash(h)));
#if defined(SHADER_VISIBILITY_RESOLVE) || defined(MG_VM_STANDALONE)
        result += source.SampleLevel(s, q, 0) * w[n];
#else
        result += source.SampleGrad(s, q, mul(m, dx), mul(m, dy)) * w[n]; // 勾配も回転させる（ミップを正しく選ぶ）
#endif
    }
    return result;
}

float4 MGVM_HexSample(uint heap, float2 uv, SamplerState s, uint seed, float randomness)
{
    Texture2D source = LoadMaterialTexture(heap);
#if defined(SHADER_VISIBILITY_RESOLVE) || defined(MG_VM_STANDALONE)
    return MGVM_HexSampleGrad(source, uv, float2(0.0f, 0.0f), float2(0.0f, 0.0f), s, seed, randomness);
#else
    return MGVM_HexSampleGrad(source, uv, ddx(uv), ddy(uv), s, seed, randomness);
#endif
}

// ---------------------------------------------------------------------------- 共通の準備
// インタープリターと専用シェーダー（マテリアルごとに生成）で同じ値を使う
#ifdef MG_VM_TIME_OVERRIDE
#define MGVM_TIME(headerTime) (MG_VM_TIME_OVERRIDE)
#else
#define MGVM_TIME(headerTime) (headerTime)
#endif
// ソリッド（3 方向投影）の向き：座標と同じ空間の法線を使う（オブジェクト空間なら回しても模様が付いてくる）。n_local ∝ n_world · Mᵀ
#define MGVM_DECLARE_CONTEXT(WORLD_SOLID)                                                                     \
    float3 normal = SafeNormalizeCommon(input.Normal, float3(0, 1, 0));                                       \
    float3 viewDirection = MG_VM_VIEW_DIRECTION(input.WorldPos, input.CameraPos);                            \
    float3 localPos = MaterialGraphObjectPosition(input.WorldPos, input.ObjectToWorld);                       \
    float3 objectScale = float3(length(input.ObjectToWorld[0].xyz), length(input.ObjectToWorld[1].xyz),       \
                                length(input.ObjectToWorld[2].xyz));                                          \
    bool worldSolid = (WORLD_SOLID);                                                                          \
    float3 solidNormal =                                                                                      \
        worldSolid ? normal : SafeNormalizeCommon(mul((float3x3)input.ObjectToWorld, normal), normal);

// ---------------------------------------------------------------------------- 本体（インタープリター）
#if !defined(MG_SPECIALIZED_PROGRAM_FILE) || defined(MG_VM_PROGRAM_TEXTURE)
MaterialGraphVmOutput EvaluateMaterialGraphVmInterpreter(uint programSlot, MaterialGraphVmInput input,
                                                         SamplerState materialSampler,
                                                         float noiseFootprint = 0.0f)
{
    MaterialGraphVmOutput output = (MaterialGraphVmOutput)0;
    output.Active = false;
    output.Out0 = int4(-1, -1, -1, -1);
    output.Out1 = int4(-1, -1, -1, -1);
    output.Out2 = int4(-1, -1, -1, -1);
    if (programSlot == 0u)
    {
        return output;
    }
#ifdef MG_VM_PROGRAM_TEXTURE
    Texture2D<float4> program = MG_VM_PROGRAM_TEXTURE;
#else
    Texture2D program = LoadMaterialTexture(programSlot - 1u);
#endif
    float4 header = program.Load(int3(0, MG_VM_ROW, 0));
    output.Out0 = (int4)program.Load(int3(1, MG_VM_ROW, 0));
    output.Out1 = (int4)program.Load(int3(2, MG_VM_ROW, 0));
    output.Out2 = (int4)program.Load(int3(3, MG_VM_ROW, 0));
    uint pc = (uint)max(header.y, 0.0f);
    uint end = min((uint)max(header.z, 0.0f), MG_VM_MAX_TEXELS);
    [branch] if ((((uint)header.w & NM_PROGRAM_FLAG) != 0u) &&
                 end <= MG_VM_MAX_TEXELS - NM_FEATURES * NM_PLANES &&
                 all(input.UV >= 0.0f) && all(input.UV <= 1.0f))
    {
        float basis[NM_FEATURES];
        NeuralMaterialFeatures(input.UV, basis);
        float4 baseColor = 0;
        float4 normalAndAo = 0;
        float4 surface = 0;
        float3 emissive = 0;
        [loop]
        for (uint feature = 0; feature < NM_FEATURES; ++feature)
        {
            const int location = (int)(end + feature);
            const float weight = basis[feature];
            baseColor += weight * program.Load(int3(location, MG_VM_ROW, 0));
            normalAndAo += weight * program.Load(int3(location + NM_FEATURES, MG_VM_ROW, 0));
            surface += weight * program.Load(int3(location + 2 * NM_FEATURES, MG_VM_ROW, 0));
            emissive += weight * program.Load(int3(location + 3 * NM_FEATURES, MG_VM_ROW, 0)).rgb;
        }
        output.Active = true;
        output.BaseColor = float4(max(baseColor.rgb, 0.0f), saturate(baseColor.a));
        float3 normal = normalAndAo.xyz;
        float normalLengthSquared = dot(normal, normal);
        output.Normal = normalLengthSquared > 1e-8f ? normal * rsqrt(normalLengthSquared) : float3(0, 0, 1);
        output.AO = saturate(normalAndAo.w);
        output.Metallic = saturate(surface.x);
        output.Roughness = saturate(surface.y);
        output.Opacity = saturate(surface.z);
        output.OpacityMask = saturate(surface.w);
        output.Emissive = max(emissive, 0.0f);
        output.NormalIntensity = 1.0f;
        return output;
    }
    float time = MGVM_TIME(header.x);
    const uint headerFlags = (uint)header.w;
    const bool hasContextFlags = (headerFlags & 8u) != 0u;
    const float3 normal = SafeNormalizeCommon(input.Normal, float3(0, 1, 0));
    const float3 viewDirection = MG_VM_VIEW_DIRECTION(input.WorldPos, input.CameraPos);
    const bool worldSolid = (headerFlags & 2u) != 0u;
    float3 localPos = float3(0, 0, 0);
    [branch] if (!hasContextFlags || (headerFlags & 16u) != 0u)
    {
        localPos = MaterialGraphObjectPosition(input.WorldPos, input.ObjectToWorld);
    }
    float3 objectScale = float3(1, 1, 1);
    [branch] if (!hasContextFlags || (headerFlags & 32u) != 0u)
    {
        objectScale = float3(length(input.ObjectToWorld[0].xyz), length(input.ObjectToWorld[1].xyz),
                             length(input.ObjectToWorld[2].xyz));
    }
    float3 solidNormal = normal;
    [branch] if (!worldSolid && (!hasContextFlags || (headerFlags & 64u) != 0u))
    {
        solidNormal = SafeNormalizeCommon(mul((float3x3)input.ObjectToWorld, normal), normal);
    }

    float4 R[MG_VM_REGS];
#ifdef MG_VM_FULL_REGISTER_INIT
    // 全レジスタを 0 にする（従来の動作）。下の部分初期化で DXC が警告（-WX でエラー）を出す場合は、これを定義する
    [unroll] for (uint r = 0; r < MG_VM_REGS; ++r)
    {
        R[r] = 0;
    }
#else
    // プログラムが使うレジスタだけを 0 にする（ヘッダー w の bit 8 以上 = 使うレジスタ数。命令は割り当てたレジスタしか読まない）。
    // 値が無い（0）場合は、従来どおり全レジスタを初期化する
    uint registerCount = headerFlags >> 8u;
    if (registerCount == 0u || registerCount > MG_VM_REGS)
    {
        registerCount = MG_VM_REGS;
    }
    [loop] for (uint r = 0; r < registerCount; ++r)
    {
        R[r] = 0;
    }
#endif

    [loop] for (uint stepIndex = 0; stepIndex < MG_VM_MAX_STEPS && pc < end; ++stepIndex)
    {
        float4 head = program.Load(int3((int)(pc), MG_VM_ROW, 0));
        uint op = (uint)head.x;
        uint dst = min((uint)max(head.y, 0.0f), MG_VM_REGS - 1u);
        uint instructionTexels = max((uint)head.z, 1u);
        uint argTexels = (uint)head.w;
        float4 a = float4(0, 0, 0, 0);
        float4 b = float4(0, 0, 0, 0);
        float4 c = float4(0, 0, 0, 0);
        float4 d = float4(0, 0, 0, 0);
        if (argTexels > 0u)
        {
            const uint4 i0 = (uint4)clamp(program.Load(int3((int)(pc + 1u), MG_VM_ROW, 0)), 0.0f, MG_VM_REGS - 1.0f);
            a = R[i0.x];
            b = R[i0.y];
            c = R[i0.z];
            d = R[i0.w];
        }
        // 即値のテクセルが無い命令（長さ = 1 + 引数テクセル）では、次の命令の先頭を読んでしまうので読まない
        float4 imm = float4(0, 0, 0, 0);
        if (instructionTexels > 1u + argTexels)
        {
            imm = program.Load(int3((int)(pc + 1u + argTexels), MG_VM_ROW, 0));
        }
        float4 result = 0;
        switch (op)
        {
#define MGVM_INTERPRETER 1
#define MGVM_OP 0
#define MGVM_CASE(x) case x: {
#define MGVM_END_CASE } break;
#define MGVM_DEFAULT default: {
#define MGVM_ARGS1 ((uint4)clamp(program.Load(int3((int)(pc + 2u), MG_VM_ROW, 0)), 0.0f, MG_VM_REGS - 1.0f))
#define MGVM_ARGS2 ((uint4)clamp(program.Load(int3((int)(pc + 3u), MG_VM_ROW, 0)), 0.0f, MG_VM_REGS - 1.0f))
#define MGVM_IMM1 (program.Load(int3((int)(pc + 2u + argTexels), MG_VM_ROW, 0)))
#include "MaterialGraphVMOps.hlsli"
#undef MGVM_INTERPRETER
#undef MGVM_OP
#undef MGVM_CASE
#undef MGVM_END_CASE
#undef MGVM_DEFAULT
#undef MGVM_ARGS1
#undef MGVM_ARGS2
#undef MGVM_IMM1
        }
        R[dst] = result;
        pc += instructionTexels;
    }

    output.Active = true;
    output.BaseColor = output.Out0.x >= 0 ? R[min((uint)output.Out0.x, MG_VM_REGS - 1u)] : float4(1, 1, 1, 1);
    output.Metallic = output.Out0.y >= 0 ? R[min((uint)output.Out0.y, MG_VM_REGS - 1u)].x : 0.0f;
    output.Roughness = output.Out0.z >= 0 ? R[min((uint)output.Out0.z, MG_VM_REGS - 1u)].x : 0.5f;
    output.Normal = output.Out0.w >= 0 ? R[min((uint)output.Out0.w, MG_VM_REGS - 1u)].xyz : float3(0, 0, 1);
    output.Emissive = output.Out1.x >= 0 ? R[min((uint)output.Out1.x, MG_VM_REGS - 1u)].xyz : float3(0, 0, 0);
    output.Opacity = output.Out1.y >= 0 ? R[min((uint)output.Out1.y, MG_VM_REGS - 1u)].x : 1.0f;
    output.OpacityMask = output.Out1.z >= 0 ? R[min((uint)output.Out1.z, MG_VM_REGS - 1u)].x : 1.0f;
    output.AO = output.Out1.w >= 0 ? R[min((uint)output.Out1.w, MG_VM_REGS - 1u)].x : 1.0f;
    output.Height = output.Out2.x >= 0 ? R[min((uint)output.Out2.x, MG_VM_REGS - 1u)].x : 0.0f;
    output.NormalIntensity = output.Out2.y >= 0 ? R[min((uint)output.Out2.y, MG_VM_REGS - 1u)].x : 1.0f;
    output.Transmission = output.Out2.z >= 0 ? R[min((uint)output.Out2.z, MG_VM_REGS - 1u)].x : 0.0f;
    return output;
}
#endif


// ---------------------------------------------------------------------------- マテリアルごとの専用シェーダー
// MaterialGraphSpecialization（C++）がプログラムの構造（命令・レジスタ・即値）を固定した HLSL を生成し、
// MG_SPECIALIZED_PROGRAM_FILE に絶対パスを入れてシーンのピクセルシェーダーをコンパイルし直す（マテリアルごとの PSO）。
// 生成コードは EvaluateMaterialGraphVmSpecialized を定義する。プログラムの末尾（[header.z]）に書いた構造キーが
// 一致するときだけ使う。専用シェーダーにはインタープリターを入れない（入れるとレジスタ割り当てが
// インタープリター側に引きずられ、専用化の効果が薄れる）。CPU 側はプログラムの書き込みが GPU に届いてから
// 専用 PSO に切り替えるので、通常は必ず一致する。万一違えば、グラフを使わない値（ベイク値）で描く。
// 専用シェーダーがマスクを先に評価して切り抜くときのしきい値（呼び出し側が Surface.w を入れる）。
// 既定値では切り抜かない。後の ApplyMaterialGraphSurface の clip と同じ式なので結果は変わらない
static float g_MaterialGraphClipThreshold = -1e30f;
#ifdef MG_SPECIALIZED_PROGRAM_FILE
#include MG_SPECIALIZED_PROGRAM_FILE
#endif

MaterialGraphVmOutput EvaluateMaterialGraphVm(uint programSlot, MaterialGraphVmInput input, SamplerState materialSampler)
{
#if defined(MG_SPECIALIZED_PROGRAM_FILE) && !defined(MG_VM_PROGRAM_TEXTURE)
    MaterialGraphVmOutput output = (MaterialGraphVmOutput)0;
    output.Active = false;
    output.Out0 = int4(-1, -1, -1, -1);
    output.Out1 = int4(-1, -1, -1, -1);
    output.Out2 = int4(-1, -1, -1, -1);
    [branch] if (programSlot != 0u && MaterialGraphSpecializedMatches(LoadMaterialTexture(programSlot - 1u)))
    {
        output = EvaluateMaterialGraphVmSpecialized(programSlot, input, materialSampler);
    }
    return output;
#else
    return EvaluateMaterialGraphVmInterpreter(programSlot, input, materialSampler);
#endif
}

#ifndef MG_VM_STANDALONE
// ApplyAssetMaterial の直後に呼ぶ：色 / 金属度 / 粗さ / 発光 / AO / 不透明度を、グラフの値で置き換える
void ApplyMaterialGraphSurface(MaterialGraphVmOutput graph, AssetMaterialParameters material, inout float4 color,
                               inout float metallic, inout float roughness, inout float4 emissionAO)
{
    if (!graph.Active)
    {
        return;
    }
    if (graph.Out0.x >= 0)
    {
        color.rgb = graph.BaseColor.rgb;
    }
    if (graph.Out0.y >= 0)
    {
        metallic = saturate(graph.Metallic);
    }
    if (graph.Out0.z >= 0)
    {
        roughness = saturate(graph.Roughness);
    }
    if (graph.Out1.x >= 0)
    {
        emissionAO.rgb = max(graph.Emissive, 0.0f);
    }
    if (graph.Out1.w >= 0)
    {
        emissionAO.a = lerp(1.0f, saturate(graph.AO), material.Surface.y);
    }
    const uint surface = MGSPEC_SURFACE(material.Textures.w & 3u);
    if (surface == 1u)
    {
        float mask = graph.Out1.z >= 0 ? graph.OpacityMask : (graph.Out0.x >= 0 ? graph.BaseColor.a : 1.0f);
#ifndef SHADER_VISIBILITY_RESOLVE
        clip(mask - material.Surface.w);
#endif
        color.a = 1.0f;
    }
    else if (surface == 2u)
    {
        if (graph.Out1.y >= 0)
        {
            color.a = saturate(graph.Opacity);
        }
        else if (graph.Out0.x >= 0)
        {
            color.a = saturate(graph.BaseColor.a);
        }
    }
}

// グラフが上書きする値（ApplyMaterialGraphSurface / ApplyMaterialGraphNormal で置き換わるもの）。
// 呼び出し側はこの値を計算しなくてよい（ApplyAssetMaterial の skip、法線マップ / 高さ法線の省略）。
//  bit0 = 色（不透明のみ）、bit1 = 金属度・粗さ（両方）、bit2 = AO、bit3 = 発光、bit4 = 法線
// 専用シェーダーでは出力の接続が定数なので、評価が有効かどうかだけの分岐になる
uint MaterialGraphOwnedOutputs(MaterialGraphVmOutput graph, AssetMaterialParameters material)
{
    if (!graph.Active)
    {
        return 0u;
    }
    uint owned = 0u;
    owned |= graph.Out0.x >= 0 && (material.Textures.w & 3u) == 0u ? 1u : 0u;
    owned |= graph.Out0.y >= 0 && graph.Out0.z >= 0 ? 2u : 0u;
    owned |= graph.Out1.w >= 0 ? 4u : 0u;
    owned |= graph.Out1.x >= 0 ? 8u : 0u;
    owned |= graph.Out0.w >= 0 ? 16u : 0u;
    return owned;
}

// 法線を決めた後に呼ぶ：グラフの Normal（接空間）を、ジオメトリの法線に適用する
float3 ApplyMaterialGraphNormal(MaterialGraphVmOutput graph, AssetMaterialParameters material, float3 normal,
                                float3 geometryNormal, float3 worldPos, float2 uv)
{
    if (!graph.Active || graph.Out0.w < 0)
    {
        return normal;
    }
    float3 tangentNormal = ScaleAssetNormal(SafeNormalizeCommon(graph.Normal, float3(0, 0, 1)), material);
    return SafeNormalizeCommon(ApplyNormalMapCommon(geometryNormal, worldPos, uv, tangentNormal), normal);
}

#endif // MG_VM_STANDALONE

#endif
