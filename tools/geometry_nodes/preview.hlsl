// Vulkan プレビュー専用のシェーダー（エンジンでは使わない）。レジスターの割り当ては compile_shaders.py を参照
#include "../../shader/hlsl/GeometryNodesProgram.hlsli"
StructuredBuffer<float> Vertices : register(t4);
StructuredBuffer<float4> Instances : register(t5);
StructuredBuffer<float4> InstanceColors : register(t6);
StructuredBuffer<uint> VisibleList : register(t7);
StructuredBuffer<float> Density : register(t8);
Texture2D<float4> Texture0 : register(t40);
Texture2D<float> ShadowMap : register(t41);
Texture2D<float> SceneDepth : register(t42);
SamplerState Linear : register(s48);

cbuffer Constants : register(b0)
{
    row_major float4x4 ViewProjection;
    row_major float4x4 InverseViewProjection;
    row_major float4x4 LightViewProjection;
    float3 Camera;
    float Time;
    float3 SunDirection;
    float SunIntensity;
    float4 BaseColor;
    float3 Emissive;
    float Roughness;
    float Metallic;
    uint HasColors, HasVisible, Mode;
    float3 BoxMin;
    float StepScale;
    float3 BoxMax;
    uint Instructions;
    uint Output0;
    float SceneRadius, ShadowTexel, FogDensity;
    float3 VolumeOrigin;
    float VolumeVoxel;
    int3 VolumeSize;
    uint Selected;
    float2 UiScale;
    float2 Viewport;
};

float3 Sky(float3 d)
{
    float h = saturate(d.y);
    float3 zenith = float3(0.10f, 0.22f, 0.48f), horizon = float3(0.52f, 0.62f, 0.74f), ground = float3(0.19f, 0.175f, 0.16f);
    float3 c = d.y >= 0.0f ? lerp(horizon, zenith, pow(h, 0.55f)) : lerp(horizon, ground, saturate(-d.y * 6.0f));
    return c + float3(1.0f, 0.75f, 0.5f) * pow(saturate(dot(d, SunDirection)), 24.0f) * 0.22f;
}

float Shadow(float3 p, float3 n)
{
    float4 q = mul(float4(p + n * SceneRadius * 0.0035f, 1), LightViewProjection);
    float2 uv = q.xy * float2(0.5f, -0.5f) + 0.5f;
    if (any(uv < 0.0f) || any(uv > 1.0f) || q.z > 1.0f)
        return 1.0f;
    float lit = 0.0f;
    for (int y = -1; y <= 1; ++y)
        for (int x = -1; x <= 1; ++x)
        {
            float2 at = uv + float2(x, y) * ShadowTexel;
            float2 t = at / ShadowTexel - 0.5f;
            int2 b = int2(floor(t));
            float2 f = t - floor(t);
            float4 s;
            s.x = ShadowMap.Load(int3(b, 0)).x >= q.z - 0.0012f ? 1.0f : 0.0f;
            s.y = ShadowMap.Load(int3(b + int2(1, 0), 0)).x >= q.z - 0.0012f ? 1.0f : 0.0f;
            s.z = ShadowMap.Load(int3(b + int2(0, 1), 0)).x >= q.z - 0.0012f ? 1.0f : 0.0f;
            s.w = ShadowMap.Load(int3(b + int2(1, 1), 0)).x >= q.z - 0.0012f ? 1.0f : 0.0f;
            lit += lerp(lerp(s.x, s.y, f.x), lerp(s.z, s.w, f.x), f.y);
        }
    return lit / 9.0f;
}

float3 Shade(float3 p, float3 n, float3 albedo, float roughness, float metallic, float3 emissive, float shadow)
{
    float3 v = normalize(Camera - p);
    float nv = max(abs(dot(n, v)), 1e-3f), nl = saturate(dot(n, SunDirection));
    float3 h = normalize(v + SunDirection);
    float nh = saturate(dot(n, h)), vh = saturate(dot(v, h));
    float a = max(roughness * roughness, 0.002f), a2 = a * a;
    float3 f0 = lerp(float3(0.04f, 0.04f, 0.04f), albedo, metallic);
    float d = a2 / (3.14159265f * pow(nh * nh * (a2 - 1.0f) + 1.0f, 2.0f));
    float g = 0.5f / max(nl * sqrt(nv * nv * (1.0f - a2) + a2) + nv * sqrt(nl * nl * (1.0f - a2) + a2), 1e-5f);
    float3 f = f0 + (1.0f - f0) * pow(1.0f - vh, 5.0f);
    float3 direct = ((1.0f - f) * (1.0f - metallic) * albedo / 3.14159265f + f * d * g) * nl * shadow * SunIntensity * float3(1.0f, 0.95f, 0.87f);
    float3 r = reflect(-v, n);
    float3 fe = f0 + (max(float3(1.0f - roughness, 1.0f - roughness, 1.0f - roughness), f0) - f0) * pow(1.0f - nv, 5.0f);
    float3 up = Sky(normalize(n + float3(0, 0.35f, 0)));
    up = lerp(up, dot(up, float3(0.3f, 0.5f, 0.2f)).xxx, 0.45f);
    float3 ambient = up * albedo * (1.0f - metallic) * 0.42f + lerp(Sky(r), up, roughness) * fe * 0.5f;
    return direct + ambient + emissive;
}

float3 Fog(float3 c, float3 p)
{
    if (FogDensity <= 0.0f)
        return c;
    float3 d = p - Camera;
    float l = length(d);
    return lerp(c, Sky(float3(d.x / l, 0.04f, d.z / l)), 1.0f - exp(-l * FogDensity));
}

float3 Tone(float3 c)
{
    c *= 0.72f;
    c = c * (2.51f * c + 0.03f) / (c * (2.43f * c + 0.59f) + 0.14f);
    return saturate(c);
}

struct MeshOut
{
    float4 Position : SV_Position;
    float3 World : TEXCOORD0;
    float3 Normal : TEXCOORD1;
    float4 Color : TEXCOORD2;
};

MeshOut VS_Mesh(uint vertex : SV_VertexID, uint instance : SV_InstanceID)
{
    uint o = vertex * 12u;
    uint i = HasVisible != 0u ? VisibleList[instance] : instance;
    float3 p = float3(Vertices[o], Vertices[o + 1u], Vertices[o + 2u]), n = float3(Vertices[o + 3u], Vertices[o + 4u], Vertices[o + 5u]);
    float3 x = Instances[i * 5u].xyz, y = Instances[i * 5u + 1u].xyz, z = Instances[i * 5u + 2u].xyz;
    MeshOut r;
    r.World = x * p.x + y * p.y + z * p.z + Instances[i * 5u + 3u].xyz;
    float3 c = cross(y, z) * n.x + cross(z, x) * n.y + cross(x, y) * n.z;
    r.Normal = c * (dot(x, cross(y, z)) < 0.0f ? -1.0f : 1.0f);
    r.Color = float4(Vertices[o + 8u], Vertices[o + 9u], Vertices[o + 10u], Vertices[o + 11u]);
    if (HasColors != 0u)
        r.Color = r.Color * InstanceColors[i];
    r.Position = mul(float4(r.World, 1), Mode == 9u ? LightViewProjection : ViewProjection);
    return r;
}

float4 PS_Mesh(MeshOut i, bool front : SV_IsFrontFace) : SV_Target0
{
    float3 n = normalize(i.Normal);
    if (!front)
        n = -n;
    if (Mode == 1u) // 法線
        return float4(n * 0.5f + 0.5f, 1);
    if (Mode == 2u) // ワイヤーフレームの重ね描き
        return float4(BaseColor.rgb, 1);
    if (Mode == 4u) // 値をそのまま
        return float4(i.Color.rgb * (0.55f + 0.45f * saturate(n.y * 0.5f + 0.5f)), 1);
    float3 albedo = BaseColor.rgb * i.Color.rgb;
    return float4(Tone(Fog(Shade(i.World, n, albedo, Roughness, Metallic, Emissive, Shadow(i.World, n)), i.World)), 1);
}

struct ScreenOut
{
    float4 Position : SV_Position;
    float2 Ndc : TEXCOORD0;
};

ScreenOut VS_Screen(uint vertex : SV_VertexID)
{
    ScreenOut r;
    r.Ndc = float2(vertex == 1u ? 3.0f : -1.0f, vertex == 2u ? 3.0f : -1.0f);
    r.Position = float4(r.Ndc, 1.0f, 1);
    return r;
}

float3 Ray(float2 ndc)
{
    float4 far = mul(float4(ndc, 1, 1), InverseViewProjection);
    return normalize(far.xyz / far.w - Camera);
}

float4 PS_Sky(ScreenOut i) : SV_Target0
{
    float3 d = Ray(i.Ndc);
    if (Mode == 5u) // 作業用の地面の格子
    {
        float t = -Camera.y / d.y;
        if (d.y * Camera.y < 0.0f)
        {
            float3 p = Camera + d * t;
            float cell = pow(10.0f, floor(log(max(SceneRadius, 0.01f)) / 2.302585f)) * 0.5f;
            float2 w = max(fwidth(p.xz / cell), 1e-5f), g = abs(frac(p.xz / cell - 0.5f) - 0.5f) / w;
            float line0 = 1.0f - saturate(min(g.x, g.y));
            float2 axis = abs(p.xz) / (w * cell);
            float3 c = Tone(Sky(d)) * 0.42f;
            float fade = saturate(1.0f - length(p.xz) / (SceneRadius * 9.0f)) * saturate(1.5f - max(w.x, w.y) * 1.5f);
            c = lerp(c, float3(0.42f, 0.43f, 0.45f), line0 * 0.5f * fade);
            c = lerp(c, float3(0.70f, 0.22f, 0.22f), saturate(1.2f - axis.y) * fade);
            c = lerp(c, float3(0.24f, 0.42f, 0.75f), saturate(1.2f - axis.x) * fade);
            return float4(c, 1);
        }
        return float4(Tone(Sky(d)) * 0.42f, 1);
    }
    float sun = smoothstep(0.99985f, 0.99995f, dot(d, SunDirection));
    return float4(Tone(Sky(d) + sun * 20.0f), 1);
}

float SdfAt(float3 p)
{
    GeoContext ctx;
    ctx.Position = p;
    ctx.Normal = float3(0, 1, 0);
    ctx.Index = 0u;
    ctx.InputStride = 0u;
    float4 a, b;
    GeoRun(Instructions, uint2(Output0, Output0), ctx, a, b);
    return a.x;
}

bool BoxHit(float3 o, float3 d, out float near, out float far)
{
    float3 inv = 1.0f / (abs(d) > 1e-8f ? d : float3(1e-8f, 1e-8f, 1e-8f));
    float3 a = (BoxMin - o) * inv, b = (BoxMax - o) * inv, lo = min(a, b), hi = max(a, b);
    near = max(max(lo.x, max(lo.y, lo.z)), 0.0f);
    far = min(hi.x, min(hi.y, hi.z));
    return near < far;
}

struct SdfOut
{
    float4 Color : SV_Target0;
    float Depth : SV_Depth;
};

SdfOut PS_Sdf(ScreenOut i)
{
    float3 d = Ray(i.Ndc);
    float near, far;
    if (!BoxHit(Camera, d, near, far))
        discard;
    float t = near, epsilon = SceneRadius * 2e-4f, last = 0.0f;
    bool hit = false;
    [loop]
    for (int s = 0; s < 220 && t < far; ++s)
    {
        last = SdfAt(Camera + d * t);
        if (last < epsilon + t * 4e-4f)
        {
            hit = true;
            break;
        }
        t += max(last * StepScale, epsilon);
    }
    if (!hit)
        discard;
    float3 p = Camera + d * t;
    float e = max(epsilon * 4.0f, t * 6e-4f);
    float3 n = normalize(SdfAt(p + float3(1, -1, -1) * e) * float3(1, -1, -1) + SdfAt(p + float3(-1, -1, 1) * e) * float3(-1, -1, 1) +
                         SdfAt(p + float3(-1, 1, -1) * e) * float3(-1, 1, -1) + SdfAt(p + float3(1, 1, 1) * e) * float3(1, 1, 1));
    // 自分自身の影と遮蔽
    float shadow = Shadow(p, n), sn, sf;
    if (dot(n, SunDirection) > 0.0f && BoxHit(p, SunDirection, sn, sf))
    {
        float q = e * 6.0f;
        [loop]
        for (int k = 0; k < 60 && q < sf; ++k)
        {
            float x = SdfAt(p + n * e * 2.0f + SunDirection * q);
            shadow = min(shadow, saturate(x * 14.0f / q));
            if (shadow < 0.01f)
                break;
            q += max(x * StepScale, epsilon * 3.0f);
        }
    }
    float occlusion = saturate(SdfAt(p + n * SceneRadius * 0.05f) / (SceneRadius * 0.05f)) * 0.6f + 0.4f;
    SdfOut r;
    r.Color = float4(Tone(Fog(Shade(p, n, BaseColor.rgb, Roughness, Metallic, Emissive, shadow) * lerp(occlusion, 1.0f, shadow * 0.6f), p)), 1);
    float4 clip = mul(float4(p, 1), ViewProjection);
    r.Depth = clip.z / clip.w;
    return r;
}

float DensityAt(float3 p)
{
    float3 g = (p - VolumeOrigin) / VolumeVoxel, f = floor(g), t = g - f;
    int3 c = int3(f);
    float v[8];
    for (int k = 0; k < 8; ++k)
    {
        int3 q = c + int3(k & 1, (k >> 1) & 1, k >> 2);
        bool inside = all(q >= 0) && all(q < VolumeSize);
        v[k] = inside ? Density[uint(q.x) + uint(VolumeSize.x) * (uint(q.y) + uint(VolumeSize.y) * uint(q.z))] : 0.0f;
    }
    return lerp(lerp(lerp(v[0], v[1], t.x), lerp(v[2], v[3], t.x), t.y), lerp(lerp(v[4], v[5], t.x), lerp(v[6], v[7], t.x), t.y), t.z);
}

float4 PS_Volume(ScreenOut i) : SV_Target0
{
    float3 d = Ray(i.Ndc);
    float near, far;
    if (!BoxHit(Camera, d, near, far))
        discard;
    float4 s = mul(float4(i.Ndc, SceneDepth.Load(int3(int2(i.Position.xy), 0)).x, 1), InverseViewProjection);
    far = min(far, length(s.xyz / s.w - Camera));
    if (near >= far)
        discard;
    float size = length(BoxMax - BoxMin), dt = size / 160.0f, extinction = 14.0f / size;
    float jitter = GeoUnit(GeoHash2(uint(i.Position.x), uint(i.Position.y)));
    float transmittance = 1.0f;
    float3 light = float3(0, 0, 0);
    float c = dot(d, SunDirection), g = 0.55f;
    float phase = lerp((1.0f - g * g) / pow(abs(1.0f + g * g - 2.0f * g * c), 1.5f), 1.0f, 0.55f) * 0.32f;
    [loop]
    for (float t = near + dt * jitter; t < far && transmittance > 0.01f; t += dt)
    {
        float3 p = Camera + d * t;
        float density = max(DensityAt(p), 0.0f);
        if (density <= 0.002f)
            continue;
        float sun = 0.0f;
        for (int k = 1; k <= 6; ++k)
            sun += max(DensityAt(p + SunDirection * size * 0.03f * (float(k) - 0.5f)), 0.0f);
        float depth = sun * size * 0.03f * extinction;
        float3 scatter = SunIntensity * phase * (exp(-depth) + 0.25f * exp(-depth * 0.25f)) + Sky(float3(0, 1, 0)) * 0.75f;
        float a = exp(-density * extinction * dt);
        light += transmittance * (1.0f - a) * (scatter * BaseColor.rgb + Emissive * density);
        transmittance *= a;
    }
    return float4(Tone(light / max(1.0f - transmittance, 1e-3f)), 1.0f - transmittance);
}

struct UiOut
{
    float4 Position : SV_Position;
    float2 Uv : TEXCOORD0;
    float4 Color : TEXCOORD1;
};

UiOut VS_Ui(float2 position : POSITION, float2 uv : TEXCOORD, float4 color : COLOR)
{
    UiOut r;
    r.Position = float4(position.x * UiScale.x - 1.0f, 1.0f - position.y * UiScale.y, 0, 1);
    r.Uv = uv;
    r.Color = color;
    return r;
}

float4 PS_Ui(UiOut i) : SV_Target0
{
    return i.Color * Texture0.Sample(Linear, i.Uv);
}
