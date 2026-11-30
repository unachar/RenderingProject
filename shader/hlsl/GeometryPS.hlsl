#define SHADER_3D
#define POM_PIXEL_DEPTH_OUTPUT
#include "common.hlsl"

Texture2D TextureBaseColor : register(t0);
Texture2D TextureNormal : register(t2);
SamplerState Sampler : register(s0);

#include "MaterialSurface.hlsli"
#include "NormalMapDecode.hlsli"
#include "DisplacementHeight.hlsli"
#include "DisplacementDetail.hlsli"

cbuffer MeshDispatchConstants : register(b4)
{
    uint MeshIndexCount;
    uint MeshIndexMode;
    uint OcclusionPhase;
    uint PreviousHiZValid;
    uint CurrentHiZValid;
    uint HiZWidth;
    uint HiZHeight;
    uint HiZMipCount;
    float3 MeshLocalCenter;
    uint MeshFrustumEnabled;
    float3 MeshLocalExtents;
    uint MeshletBase;
};

PS_OUTPUT_GEOMETRY_DEPTH main(PSInput3D input, bool frontFace : SV_IsFrontFace)
{
    PS_OUTPUT_GEOMETRY_DEPTH output;
    // ディスプレイスメントの細部法線用の微分（clip / 分岐より前に取る）
    const float3 displacementDpdx = ddx(input.WorldPos);
    const float3 displacementDpdy = ddy(input.WorldPos);
    const float2 displacementDuvdx = ddx(input.TexCoord);
    const float2 displacementDuvdy = ddy(input.TexCoord);

    if ((MeshFrustumEnabled & 2u) != 0u)
    {
        output = (PS_OUTPUT_GEOMETRY_DEPTH)0;
        output.Color = float4(input.Diffuse.rgb, 1.0f);
        output.Normal = MakeGBufferNormal(normalize(input.Normal));
        output.Depth = saturate(input.Position.z);
        output.HardwareDepth = input.Position.z;
        output.EmissionAO.a = 1.0f;
        return output;
    }

#ifdef SHADER_GPU_DRIVEN
    AssetMaterialParameters assetMaterial = LoadAssetMaterial(materialID);
#else
    AssetMaterialParameters assetMaterial = LoadAssetMaterial(0);
#endif
    AssetParallaxResult pom =
        ApplyAssetParallaxEx(assetMaterial, input.TexCoord, input.WorldPos, input.Normal, input.CameraPos, Sampler);
    float2 materialUv = pom.Uv;
    float materialPartId = MaterialMode == 1 ? ResolveLiveToonMaterialClass(input.Diffuse.a, (float)ShaderClass) : max(input.Diffuse.a, 0.0f);
    materialPartId -= step(100.0f, materialPartId) * 100.0f;
    float4 baseColor = float4(input.Diffuse.rgb, 1.0f);
    if (assetMaterial.Surface.z > 0.5f)
    {
        baseColor = float4(1, 1, 1, 1);
    }
    float3 normal = input.Normal;
    // チャンク Plane はメッシュシェーダー（このシェーダー）で描かれる。以前はここに細部法線がなく、
    // 通常の頂点パス（DeferredPS）で描くチャンクなしの Plane だけピクセル単位の陰影が付いていた（ぼやけの原因）
    normal = ApplyDisplacementDetailNormal(normal, displacementDpdx, displacementDpdy, input.TexCoord,
                                           displacementDuvdx, displacementDuvdy, Sampler);
    if (UseTexture)
    {
        baseColor *= SampleMaterialBiasCommon(TextureBaseColor, Sampler, materialUv);
    }

    float assetMetallic = mMetallic;
    float assetRoughness = mRoughness;
    float4 assetEmissionAO;
    ApplyAssetMaterial(assetMaterial, materialUv, Sampler, baseColor, assetMetallic, assetRoughness,
                       assetEmissionAO);
    // マテリアルグラフの描画時評価（3D 位置で評価）
    MaterialGraphVmOutput materialGraph = (MaterialGraphVmOutput)0;
    [branch] if (MaterialGraphProgramSlot(assetMaterial) != 0u)
    {
        MaterialGraphVmInput graphInput;
        graphInput.FaceSign = frontFace ? 1.0f : -1.0f;
        graphInput.DepthSeparation = 1e20f;
        graphInput.WorldPos = input.WorldPos;
        graphInput.PixelPos = input.Position.xy;
        MaterialGraphSetObject(graphInput, World, ObjectBoundsCenter.xyz,
                               ObjectBoundsExtents.w > 0.5f ? ObjectBoundsExtents.xyz : float3(0, 0, 0),
                               (uint)ObjectBoundsCenter.w, ObjectBoundsExtents.w > 0.5f || ObjectBoundsCenter.w > 0.5f);
        graphInput.Normal = input.Normal;
        graphInput.CameraPos = input.CameraPos;
        graphInput.UV = materialUv;
        graphInput.VertexColor = input.Diffuse;
        materialGraph = EvaluateMaterialGraphVm(MaterialGraphProgramSlot(assetMaterial), graphInput, Sampler);
        ApplyMaterialGraphSurface(materialGraph, assetMaterial, baseColor, assetMetallic, assetRoughness,
                                  assetEmissionAO);
    }
    output.EmissionAO = assetEmissionAO;
    clip(baseColor.a - 0.01f);

    if (UseNormalMap != 0)
    {
        float3 tangentNormal = DecodeTangentNormalSample(SampleMaterialBiasCommon(TextureNormal, Sampler, materialUv));
        normal = ApplyNormalMapCommon(normal, input.WorldPos, input.TexCoord,
                                      ScaleAssetNormal(tangentNormal, assetMaterial));
    }
    else
    {
        // 法線マップが無いときは POM の高さマップから法線を作る。
        normal = ApplyAssetHeightNormal(assetMaterial, normal, input.WorldPos, input.TexCoord, materialUv, Sampler);
    }
    normal = ApplyMaterialGraphNormal(materialGraph, assetMaterial, normal, input.Normal, input.WorldPos, input.TexCoord);

    output.Color = baseColor;
    output.Color.a = EncodeGBufferBaseColorAlpha(assetMaterial, baseColor.a);
    output.Normal = MakeGBufferNormal(normal);
    output.Normal.a = -AssetParallaxRayDistance(pom);

    output.Depth = AssetParallaxPixelDepth(pom, input.WorldPos, input.CameraPos, saturate(input.Position.z));
    output.HardwareDepth = min(output.Depth.x, input.Position.z);
    MaterialPartShaderParams partParams = ResolveMaterialPartParams(materialPartId);
    bool usePartParams = MaterialMode != 1;
    output.Material.r = usePartParams ? partParams.Basic.x : assetMetallic;
    output.Material.g = usePartParams ? partParams.Basic.y : assetRoughness;
    output.Material.b = usePartParams ? partParams.Basic.z : mFresnel;
    output.Material.a = materialPartId;
    output.Shadow = usePartParams ? float4(partParams.Shadow0.x, partParams.Shadow0.y, partParams.Shadow0.z, 0.0f)
                                  : float4(ShadowThreshold, ShadowSoftness, ShadowStrength, 0.0f);
    output.Shadow.a = EncodeShadingModel(assetMaterial, 0.0f);
    WriteAssetParallaxSelfShadow(pom, input.WorldPos, Sampler, output.Shadow, output.Material.a);

    return output;
}



