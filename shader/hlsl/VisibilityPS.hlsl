#define SHADER_3D
#include "common.hlsl"
#include "VisibilityCommon.hlsl"
#include "NormalMapDecode.hlsli"
#include "ToonLighting.hlsli"

Texture2D g_Texture : register(t0);
Texture2D g_NormalTexture : register(t2);
SamplerState g_SamplerState : register(s0);

uint4 main(PSInput3D input) : SV_Target0
{
    float materialPartId = MaterialMode == 1 ? ResolveLiveToonMaterialClass(input.Diffuse.a, (float)ShaderClass) : max(input.Diffuse.a, 0.0f);
    // SNI ヘッドマスク: materialPartId + 100.0f でエンコードされている
    float headMask = step(100.0f, materialPartId);
    materialPartId = materialPartId - headMask * 100.0f;
    float4 baseColor = float4(input.Diffuse.rgb, 1.0f);
    float3 normal = input.Normal.xyz * ((FlipNormal != 0) ? -1.0f : 1.0f);
    if (UseNormalMap != 0)
    {
        float3 tangentNormal = DecodeTangentNormalSample(g_NormalTexture.Sample(g_SamplerState, input.TexCoord));
        float3 tangent = SafeNormalizeCommon(mul(float3(1.0f, 0.0f, 0.0f), (float3x3)World), float3(1.0f, 0.0f, 0.0f));
        float3 bitangent =
            SafeNormalizeCommon(mul(float3(0.0f, -1.0f, 0.0f), (float3x3)World), float3(0.0f, 0.0f, 1.0f));
        normal = SafeNormalizeCommon(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * normal,
                                     normal);
    }
    if (UseTexture != 0)
    {
        baseColor *= g_Texture.Sample(g_SamplerState, input.TexCoord);
    }
    clip(baseColor.a - 0.01f);

    // 球面法線補間 (SNI): ヘッドマスク (materialPartId + 100 でエンコード) がある部位だけ補間する
    if (headMask > 0.5f)
    {
        float3 sniNormal = SafeNormalizeCommon(input.SniVector, normal);
        normal = lerp(normal, sniNormal, headMask);
    }

    float outMetallic = mMetallic;
    float outRoughness = mRoughness;
    float outFresnel = mFresnel;
    float outShadowThreshold = ShadowThreshold;
    float outShadowSoftness = ShadowSoftness;
    float outShadowStrength = ShadowStrength;
    if (MaterialMode != 1)
    {
        MaterialPartShaderParams part = ResolveMaterialPartParams(materialPartId);
        outMetallic = part.Basic.x;
        outRoughness = part.Basic.y;
        outFresnel = part.Basic.z;
        outShadowThreshold = part.Shadow0.x;
        outShadowSoftness = part.Shadow0.y;
        outShadowStrength = part.Shadow0.z;
    }
    return PackVisibilityPayload(baseColor.rgb, normal, saturate(input.Position.z), outMetallic, outRoughness,
                                 outFresnel, materialPartId, outShadowThreshold, outShadowSoftness, outShadowStrength);
}
