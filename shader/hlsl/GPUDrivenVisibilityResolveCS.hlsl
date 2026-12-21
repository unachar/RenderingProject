#define SHADER_GPU_DRIVEN
#define SHADER_VISIBILITY_RESOLVE
#define POM_LIGHT_CBV
#define main EvaluateMaterial
#include "DeferredPS.hlsl"
#undef main
#include "VisibilityReconstruct.hlsli"
Texture2D<uint4> Visibility : register(t36);
Texture2D<float> HardwareDepth : register(t45);
RWTexture2D<float4> OutColor : register(u0);
RWTexture2D<float4> OutNormal : register(u1);
RWTexture2D<float> OutDepth : register(u2);
RWTexture2D<float4> OutMaterial : register(u3);
RWTexture2D<float4> OutShadow : register(u4);
RWTexture2D<float4> OutEmission : register(u5);

void Store(uint2 p, GBufferOutput v, float depth)
{
    OutColor[p] = v.Color;
    OutNormal[p] = v.Normal;
    OutDepth[p] = depth;
    OutMaterial[p] = v.Material;
    OutShadow[p] = v.Shadow;
    OutEmission[p] = v.EmissionAO;
}

float2 UnpackUnorm16x2(uint value)
{
    return float2(value & 0xffffu, value >> 16u) / 65535.0f;
}

float3 DecodeOctahedron(float2 encoded)
{
    float2 f = encoded * 2.0f - 1.0f;
    float3 normal = float3(f, 1.0f - abs(f.x) - abs(f.y));
    if (normal.z < 0.0f)
    {
        float2 direction = float2(normal.x >= 0.0f ? 1.0f : -1.0f, normal.y >= 0.0f ? 1.0f : -1.0f);
        normal.xy = (1.0f - abs(normal.yx)) * direction;
    }
    return normalize(normal);
}

void ResolvePacked(uint2 pixel, uint4 payload)
{

    OutEmission[pixel] = float4(0, 0, 0, 1);
    if ((payload.w & 0x80000000u) == 0u)
    {
        OutColor[pixel] = float4(0.1f, 0.2f, 0.4f, 1.0f);
        OutNormal[pixel] = float4(0.5f, 1.0f, 0.5f, 1.0f);
        OutDepth[pixel] = 0.0f;
        OutMaterial[pixel] = float4(0.0f, 0.0f, 0.0f, -1.0f);
        OutShadow[pixel] = float4(0.0f, 0.0f, 0.0f, 1.0f);
        return;
    }

    float4 packedColor =
        float4(payload.x & 0xffu, (payload.x >> 8u) & 0xffu, (payload.x >> 16u) & 0xffu, (payload.x >> 24u) & 0xffu) /
        255.0f;
    float3 normal = DecodeOctahedron(UnpackUnorm16x2(payload.y));
    float depth = HardwareDepth.Load(int3(pixel, 0));
    float metallic = ((payload.z >> 16u) & 0xffu) / 255.0f;
    float roughness = ((payload.z >> 24u) & 0xffu) / 255.0f;
    float fresnel = (payload.w & 0xffu) / 255.0f;
    float materialPart = (float)((payload.w >> 8u) & 0xffu);
    float shadowThreshold = ((payload.w >> 16u) & 0xffu) / 255.0f;
    float shadowSoftness = ((payload.w >> 24u) & 0x7fu) / 127.0f;

    OutColor[pixel] = float4(packedColor.rgb, 1.0f);
    OutNormal[pixel] = float4(normal * 0.5f + 0.5f, 1.0f);
    OutDepth[pixel] = depth;
    OutMaterial[pixel] = float4(metallic, roughness, fresnel, materialPart);
    // Packed primitives have no POM; Toon alpha must encode zero occlusion.
    float shadowAlpha = IsLiveToonClass(materialPart) ? 0.0f : 1.0f;
    OutShadow[pixel] = float4(shadowThreshold, shadowSoftness, packedColor.a, shadowAlpha);
}

bool CanShareVisibilityMaterial(uint material)
{
#ifndef MG_GRAPH_DISABLED
    // 材質アップロード時に決まる条件だけをキャッシュ。面 ID・法線・深度・前フレーム姿勢は毎回検査する。
    uint cached = gSceneMaterials.Load(material * GPU_SCENE_MATERIAL_STRIDE + 60u);
    [branch] if (cached == 1u || cached == 2u)
        return cached == 2u;
#endif
    uint4 metadata = gSceneMaterials.Load4(material * GPU_SCENE_MATERIAL_STRIDE + 32u);
    AssetMaterialParameters asset = LoadAssetMaterial(material);
    // POM はピクセルごとに UV・深度・影が変わるので、2x2 共有シェーディングから外す。
    // マテリアルグラフ（描画時評価）は位置ごとに値が変わるので共有しない
    return asset.Noise[0].Width == 0u && asset.Noise[1].Width == 0u && asset.Noise[2].Width == 0u &&
            MaterialGraphProgramSlot(asset) == 0u &&
            (metadata.z & 1u) == 0 && metadata.y == 0xffffffffu &&
            (asset.Surface.z < .5 || (all(asset.Textures.xyz >= 512u) &&
                                      (asset.Parallax.x <= 0.0f || asset.Parallax.z < 0.0f)));
}

[numthreads(8, 8, 1)] void main(uint3 thread : SV_DispatchThreadID) {
    uint w, h;
    Visibility.GetDimensions(w, h);
    uint2 extent = uint2(w, h);
    uint2 base = thread.xy * 2;
    if (any(base >= extent))
    {
        return;
    }
    uint4 ids[4];
    PSInput3D inputs[4];
    bool valid[4];
    bool share = MaterialRate != 0;
    [unroll] for (uint i = 0; i < 4; ++i)
    {
        uint2 p = base + uint2(i & 1u, i >> 1u);
        ids[i] = 0;
        inputs[i] = (PSInput3D)0;
        valid[i] = false;
        if (all(p < extent))
        {
            ids[i] = Visibility.Load(int3(p, 0));
            if ((ids[i].w & 0xc0000000u) == 0x40000000u)
            {
                valid[i] = Reconstruct(ids[i], float2(p) + .5, extent, inputs[i]);
            }
        }
        share = share && valid[i];
        if (i > 0)
        {
            share = share && all(ids[i] == ids[0]) && dot(inputs[i].Normal, inputs[0].Normal) > .9999 &&
                    all(abs(inputs[i].Diffuse - inputs[0].Diffuse) < .001) &&
                    abs(inputs[i].Position.z - inputs[0].Position.z) < 2e-5;
        }
    }
    if (share)
    {
        uint material = gSceneInstances[ids[0].x].MaterialIndex;
        share = CanShareVisibilityMaterial(material);
        [branch] if (share)
        {
            GPUInstanceData instance = gSceneInstances[ids[0].x];
            [unroll] for (uint row = 0; row < 4; ++row)
            {
                share = share && all(abs(instance.World[row] - instance.PreviousWorld[row]) < 1e-6);
            }
        }
    }
    GBufferOutput sharedValue = (GBufferOutput)0;
    // One shading call site prevents the full procedural evaluator being inlined five times.
    // Shared quads evaluate their first pixel once; other quads evaluate every valid pixel.
    [loop] for (uint i = 0; i < 4; ++i)
    {
        uint2 p = base + uint2(i & 1u, i >> 1u);
        if (any(p >= extent))
        {
            continue;
        }
        if (valid[i])
        {
            if (!share || i == 0u)
            {
                sharedValue = Shade(inputs[i], ids[i], extent);
            }
            GBufferOutput value = sharedValue;
            // 非共有時は POM のピクセル深度オフセット込みの深度を書く。
            Store(p, value, share ? inputs[i].Position.z : value.Depth.x);
        }
        else
        {
            // The gather already read this exact texel, including failed triangle IDs.
            ResolvePacked(p, ids[i]);
        }
    }
}


