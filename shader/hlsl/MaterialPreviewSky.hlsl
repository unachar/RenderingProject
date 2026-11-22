// マテリアルエディターのプレビュー背景（スカイボックス）。
// プレビュー用の立方体をカメラ中心に置き、各頂点の向きで緯度経度の環境マップを引く。
// 物体のライティング（modelshaderPS の SampleEnvironmentLatLong）と同じ t6 / s0 / UV 変換を使う。
#define SHADER_3D
#include "common.hlsl"

Texture2D<float4> EnvironmentTexture : register(t6);
SamplerState g_SamplerState : register(s0);

struct SkyVertex
{
    float3 Position : POSITION;
};

struct SkyPixel
{
    float4 Position : SV_Position;
    float3 Direction : TEXCOORD0;
};

SkyPixel VSMain(SkyVertex input)
{
    SkyPixel output;
    // 平行移動を打ち消すため、カメラ位置を原点に置いて向きだけを投影する（深度は使わない）。
    float4 world = float4(CameraPos + input.Position, 1.0f);
    output.Position = mul(mul(world, View), Projection);
    output.Direction = input.Position;
    return output;
}

float4 PSMain(SkyPixel input) : SV_Target
{
    const float PI = 3.14159265358979323846f;
    float3 dir = SafeNormalizeCommon(input.Direction, float3(0.0f, 1.0f, 0.0f));
    float2 uv = float2(frac(atan2(dir.z, dir.x) / (2.0f * PI) + 0.5f), acos(clamp(dir.y, -1.0f, 1.0f)) / PI);
    return float4(EnvironmentTexture.SampleLevel(g_SamplerState, uv, 0.0f).rgb, 1.0f);
}
