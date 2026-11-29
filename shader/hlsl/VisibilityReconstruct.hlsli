#ifndef VISIBILITY_RECONSTRUCT_INCLUDED
#define VISIBILITY_RECONSTRUCT_INCLUDED
// =====================================================================================================
// Visibility バッファの三角形 ID から、任意の画素位置の頂点属性を復元する
//   GPUDrivenVisibilityResolveCS（内部解像度の G-buffer）と GPUDrivenDisplayDetailCS（表示解像度の再評価）で共有する。
//   使う側は DeferredPS.hlsl（SHADER_GPU_DRIVEN）を先に include しておく（PSInput3D・gSceneInstances・View・Projection）。
// =====================================================================================================
ByteAddressBuffer Vertices : register(t33);
ByteAddressBuffer Indices : register(t34);
StructuredBuffer<uint4> Geometry : register(t35);

struct VertexData
{
    float3 P, N;
    float2 U;
    float4 C;
};

VertexData Vertex(uint index)
{
    uint a = index * 48u;
    VertexData v;
    v.P = asfloat(Vertices.Load3(a));
    v.N = asfloat(Vertices.Load3(a + 12));
    v.U = asfloat(Vertices.Load2(a + 24));
    v.C = asfloat(Vertices.Load4(a + 32));
    return v;
}

float Cross2(float2 a, float2 b)
{
    return a.x * b.y - a.y * b.x;
}

// pixel：extent の画素座標（画素中心は +0.5）。三角形の外側の位置は外挿する。
// bary：画面空間の重心座標。すべて 0 以上なら pixel は三角形の内側。
bool ReconstructWithBarycentrics(uint4 id, float2 pixel, uint2 extent, out PSInput3D input, out float3 bary)
{
    input = (PSInput3D)0;
    bary = -1;
    uint4 geometry = Geometry[id.y];
    if (geometry.w == 0 || id.z >= geometry.y / 3u)
    {
        return false;
    }
    uint3 index = Indices.Load3((geometry.x + id.z * 3u) * 4u) + geometry.zzz;
    VertexData a = Vertex(index.x), b = Vertex(index.y), c = Vertex(index.z);
    GPUInstanceData instance = gSceneInstances[id.x];
    float4 wa = mul(float4(a.P, 1), instance.World);
    float4 wb = mul(float4(b.P, 1), instance.World);
    float4 wc = mul(float4(c.P, 1), instance.World);
    float4 ca = mul(mul(wa, View), Projection);
    float4 cb = mul(mul(wb, View), Projection);
    float4 cc = mul(mul(wc, View), Projection);
    if (min(abs(ca.w), min(abs(cb.w), abs(cc.w))) < 1e-7)
    {
        return false;
    }
    float2 pa = ca.xy / ca.w;
    float2 pb = cb.xy / cb.w;
    float2 pc = cc.xy / cc.w;
    float2 p = pixel / float2(extent) * float2(2, -2) + float2(-1, 1);
    float determinant = Cross2(pb - pa, pc - pa);
    if (abs(determinant) < 1e-12)
    {
        return false;
    }
    bary.y = Cross2(p - pa, pc - pa) / determinant;
    bary.z = Cross2(pb - pa, p - pa) / determinant;
    bary.x = 1 - bary.y - bary.z;
    float depth = dot(bary, float3(ca.z / ca.w, cb.z / cb.w, cc.z / cc.w));
    float3 weights = bary / float3(ca.w, cb.w, cc.w);
    float sum = weights.x + weights.y + weights.z;
    if (abs(sum) < 1e-9)
    {
        return false;
    }
    weights /= sum;
    input.Position = float4(pixel, saturate(depth), 1);
    input.WorldPos = wa.xyz * weights.x + wb.xyz * weights.y + wc.xyz * weights.z;
    input.ViewPos = mul(float4(input.WorldPos, 1), View).xyz;
    input.Normal = normalize(mul(a.N * weights.x + b.N * weights.y + c.N * weights.z, (float3x3)instance.World));
    input.TexCoord = a.U * weights.x + b.U * weights.y + c.U * weights.z;
    input.Diffuse = a.C * weights.x + b.C * weights.y + c.C * weights.z;
    input.CameraPos = CameraPos;
    input.InstanceID = id.x;
    return all(isfinite(input.WorldPos)) && all(isfinite(input.TexCoord));
}

bool Reconstruct(uint4 id, float2 pixel, uint2 extent, out PSInput3D input)
{
    float3 bary;
    return ReconstructWithBarycentrics(id, pixel, extent, input, bary);
}

#if GEOMETRIC_SPECULAR_AA
void PrepareVisibilityMaterialGradients(PSInput3D input, uint4 id, uint2 extent)
{
    PSInput3D x, y;
    bool vx = Reconstruct(id, input.Position.xy + float2(1, 0), extent, x);
    bool vy = Reconstruct(id, input.Position.xy + float2(0, 1), extent, y);
    VisibilityUvDx = vx ? x.TexCoord - input.TexCoord : 0;
    VisibilityUvDy = vy ? y.TexCoord - input.TexCoord : 0;
    VisibilityWorldDx = vx ? x.WorldPos - input.WorldPos : 0;
    VisibilityWorldDy = vy ? y.WorldPos - input.WorldPos : 0;
    // Reconstruct extrapolates this triangle, never a neighboring visibility-buffer triangle.
    VisibilityNormalDx = GeometricSpecularAA::NormalDifference(input.Normal.xyz, x.Normal.xyz, vx);
    VisibilityNormalDy = GeometricSpecularAA::NormalDifference(input.Normal.xyz, y.Normal.xyz, vy);
}
#endif

// extent の画素間隔で微分を取ってマテリアルを評価する（表示解像度なら表示解像度の足跡でテクスチャを読む）。
GBufferOutput Shade(PSInput3D input, uint4 id, uint2 extent)
{
#if GEOMETRIC_SPECULAR_AA
    PrepareVisibilityMaterialGradients(input, id, extent);
#else
    // Preserve the original OFF path, including compiler inlining and operation order.
    PSInput3D x, y;
    bool vx = Reconstruct(id, input.Position.xy + float2(1, 0), extent, x);
    bool vy = Reconstruct(id, input.Position.xy + float2(0, 1), extent, y);
    VisibilityUvDx = vx ? x.TexCoord - input.TexCoord : 0;
    VisibilityUvDy = vy ? y.TexCoord - input.TexCoord : 0;
    VisibilityWorldDx = vx ? x.WorldPos - input.WorldPos : 0;
    VisibilityWorldDy = vy ? y.WorldPos - input.WorldPos : 0;
#endif
    return EvaluateMaterial(input, (id.w & 1u) != 0);
}
#endif
