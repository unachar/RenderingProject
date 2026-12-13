#define SHADER_3D
// 影はシャドウマップ解像度で描くので、表示用の Mip LOD バイアスは掛けない。
#define RP_NO_MATERIAL_MIP_BIAS
#include "common.hlsl"
#include "MaterialSurface.hlsli"
#include "PhysicalGlass.hlsli"

Texture2D<float4> BaseTexture : register(t0);
Texture2DArray<float> PreviousPeelDepth : register(t29);
SamplerState MaterialSampler : register(s0);

float4 main(float4 position : SV_POSITION, float2 uv : TEXCOORD, float vertexOpacity : COLOR,
            float3 worldPosition : TEXCOORD1, float3 normalWS : NORMAL)
    : SV_TARGET
{
    // PBRPadding.x = ShadowMode（3 = Transmittance）。y は ShadowCutoff。
    clip(0.5f - abs(PBRPadding.x - 3.0f));
    if (ShadowTransmissionParams.x > 0.5f)
    {
        float previousDepth = PreviousPeelDepth.Load(int4(int2(position.xy), 0, 0));
        clip(position.z - previousDepth - ShadowTransmissionParams.z);
    }
    AssetMaterialParameters material = LoadAssetMaterial(0);
    float4 color = UseTexture != 0 ? BaseTexture.Sample(MaterialSampler, uv) : 1.0f;
    float metallic = Metallic;
    float roughness = Roughness;
    float4 emissionAO;
    ApplyAssetMaterial(material, uv, MaterialSampler, color, metallic, roughness, emissionAO);
    float opacity = saturate(color.a * MaterialAlpha);
    clip(opacity - (1.0f / 255.0f));
    float3 toLight =
        ShadowLightPositionType.w < 0.5f ? ShadowLightDirection.xyz : ShadowLightPositionType.xyz - worldPosition;
    float cosIncident = dot(normalize(normalWS), normalize(toLight));
    // 1 つの入射面で、出口の界面を含めた板を表す。
    // 明示的な両面マテリアルは、裏から照らす開いた薄板にも対応する。
    if ((MaterialIsTransparent & 2) == 0 && ((material.Textures.w >> 2) & 3u) != 1u)
    {
        clip(cosIncident);
    }
    return float4(GlassShadowTransmission(color.rgb, opacity, cosIncident, Transparent0.x, Transparent0.y,
                                           metallic, Transparent1.yzw, Transparent1.x), 1.0f);
}



