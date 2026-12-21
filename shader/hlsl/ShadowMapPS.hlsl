#define SHADER_3D
// 影はシャドウマップ解像度で描くので、表示用の Mip LOD バイアスは掛けない。
#define RP_NO_MATERIAL_MIP_BIAS
#include "common.hlsl"
#include "MaterialSurface.hlsli"

Texture2D<float4> BaseTexture : register(t0);
SamplerState MaterialSampler : register(s0);

void main(float4 position : SV_POSITION, float2 uv : TEXCOORD, float vertexOpacity : COLOR,
          float3 worldPosition : TEXCOORD1, float3 normalWS : NORMAL)
{
    AssetMaterialParameters material = LoadAssetMaterial(0);
    float opacity = saturate(MaterialAlpha);
    if (material.Surface.z > 0.5f)
    {
        opacity *= material.BaseColor.a;
    }
    clip(opacity - (1.0f / 255.0f));
    // PBRParams の PBRPadding は CPU 側 PBRConstants::Reserved と同じ位置（x = ShadowMode, y = ShadowCutoff）。
    // 以前は y（= ShadowCutoff 既定 0.5 → round で 0 = None）を影モードとして読んでおり、
    // 全キャスターが clip されてシャドウマップ / VSM が空になっていた。
    int shadowMode = (int)round(PBRPadding.x);
    clip((float)shadowMode - 0.5f);
    clip(2.5f - (float)shadowMode);

    // Masked：アセットマテリアルのベーステクスチャ（グラフのベイク結果を含む）のアルファで、色パスと同じ
    // 閾値（Surface.w）で切り抜く。ApplyAssetMaterial の中で clip される。
    // （以前は ConstantBuffer3D の UseTexture / t0 だけを見ていたため、アセットのテクスチャが影に効かなかった）
    const uint surface = MGSPEC_SURFACE(material.Textures.w & 3u);
    if (surface == 1u)
    {
        float4 maskColor = float4(1, 1, 1, 1);
        float maskMetallic = Metallic;
        float maskRoughness = Roughness;
        float4 maskEmissionAO;
        ApplyAssetMaterial(material, uv, MaterialSampler, maskColor, maskMetallic, maskRoughness, maskEmissionAO,
                           2u | 4u | 8u);
    }

    // マテリアルグラフの不透明度（Dissolve など）も影に反映する。
    // 色パスと同じグラフ（3D 位置で評価）を評価し、Masked は Opacity Mask のしきい値で、
    // Transparent は Opacity を不透明度に掛けて影から抜く。
    // Only masked coverage or alpha-tested transparent shadows consume graph outputs.
    // Do not run the VM just to discard its result for opaque depth-only casters.
    const bool needsGraph = surface == 1u || (surface == 2u && shadowMode == 2);
    [branch] if (needsGraph && MaterialGraphProgramSlot(material) != 0u)
    {
        MaterialGraphVmInput graphInput;
        graphInput.FaceSign = 1.0f;
        graphInput.DepthSeparation = 1e20f;
        graphInput.WorldPos = worldPosition;
        graphInput.PixelPos = position.xy;
        MaterialGraphSetObject(graphInput, World, ObjectBoundsCenter.xyz,
                               ObjectBoundsExtents.w > 0.5f ? ObjectBoundsExtents.xyz : float3(0, 0, 0),
                               (uint)ObjectBoundsCenter.w, ObjectBoundsExtents.w > 0.5f || ObjectBoundsCenter.w > 0.5f);
        graphInput.Normal = normalWS;
        graphInput.CameraPos = CameraPos;
        graphInput.UV = uv;
        graphInput.VertexColor = float4(1.0f, 1.0f, 1.0f, vertexOpacity);
        MaterialGraphVmOutput graph = EvaluateMaterialGraphVm(MaterialGraphProgramSlot(material), graphInput, MaterialSampler);
        if (graph.Active)
        {
            if (surface == 1u)
            {
                float mask = graph.Out1.z >= 0 ? graph.OpacityMask : (graph.Out0.x >= 0 ? graph.BaseColor.a : 1.0f);
                clip(mask - material.Surface.w);
            }
            else if (surface == 2u)
            {
                if (graph.Out1.y >= 0)
                {
                    opacity *= saturate(graph.Opacity);
                }
                else if (graph.Out0.x >= 0)
                {
                    opacity *= saturate(graph.BaseColor.a);
                }
            }
        }
    }
    if (shadowMode == 2)
    {
        if (UseTexture != 0)
        {
            opacity *= BaseTexture.Sample(MaterialSampler, uv).a;
        }
        clip(opacity - max(PBRPadding.y, 1.0f / 255.0f));
    }
}



