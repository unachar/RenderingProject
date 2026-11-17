#define SHADER_3D
#include "common.hlsl"
#include "VisibilityCommon.hlsl"
#include "NormalMapDecode.hlsli"
#include "ToonLighting.hlsli"

Texture2D g_Texture : register(t0);
Texture2D g_NormalTexture : register(t2);
SamplerState g_SamplerState : register(s0);

#include "MaterialTextureHeap.hlsli"
#include "DisplacementHeight.hlsli"
#include "DisplacementDetail.hlsli"

uint4 PSMain(PSInput3D input) : SV_Target0
{
    float materialPartId = MaterialMode == 1 ? ResolveLiveToonMaterialClass(input.Diffuse.a, (float)ShaderClass) : max(input.Diffuse.a, 0.0f);
    materialPartId -= step(100.0f, materialPartId) * 100.0f;
    float4 baseColor = float4(input.Diffuse.rgb, 1.0f);
    float3 normal = input.Normal * (FlipNormal != 0 ? -1.0f : 1.0f);
    // ディスプレイスメント：頂点（細分化の格子）で表せない細部をピクセル単位の法線で足す
    normal = ApplyDisplacementDetailNormal(normal, ddx(input.WorldPos), ddy(input.WorldPos), input.TexCoord,
                                           ddx(input.TexCoord), ddy(input.TexCoord), g_SamplerState);
    if (UseNormalMap != 0)
    {
        float3 tangentNormal = DecodeTangentNormalSample(g_NormalTexture.Sample(g_SamplerState, input.TexCoord));
        float3 tangent = normalize(mul(float3(1.0f, 0.0f, 0.0f), (float3x3)World));
        float3 bitangent = normalize(mul(float3(0.0f, -1.0f, 0.0f), (float3x3)World));
        normal = normalize(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * normal);
    }
    if (UseTexture != 0)
    {
        baseColor *= g_Texture.Sample(g_SamplerState, input.TexCoord);
    }
    clip(baseColor.a - 0.01f);
    MaterialPartShaderParams part = ResolveMaterialPartParams(materialPartId);
    bool usePart = MaterialMode != 1;
    return PackVisibilityPayload(baseColor.rgb, normal, saturate(input.Position.z), usePart ? part.Basic.x : mMetallic,
                                 usePart ? part.Basic.y : mRoughness, usePart ? part.Basic.z : mFresnel, materialPartId,
                                 usePart ? part.Shadow0.x : ShadowThreshold, usePart ? part.Shadow0.y : ShadowSoftness,
                                 usePart ? part.Shadow0.z : ShadowStrength);
}

