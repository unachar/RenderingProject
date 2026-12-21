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

// Invariant attributes needed to evaluate any pixel on this triangle.
struct VisibilityTriangle
{
    VertexData a, b, c;
    float3x3 worldNormal;
    float4 wa, wb, wc;
    float4 ca, cb, cc;
    float2 pa, pb, pc;
    float determinant;
};

bool PrepareVisibilityTriangle(uint4 id, out VisibilityTriangle t)
{
    t = (VisibilityTriangle)0;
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
    float determinant = Cross2(pb - pa, pc - pa);
    if (abs(determinant) < 1e-12)
    {
        return false;
    }
    t.a = a; t.b = b; t.c = c;
    t.worldNormal = (float3x3)instance.World;
    t.wa = wa; t.wb = wb; t.wc = wc;
    t.ca = ca; t.cb = cb; t.cc = cc;
    t.pa = pa; t.pb = pb; t.pc = pc;
    t.determinant = determinant;
    return true;
}

// Evaluate the original perspective-correct interpolant, including off-triangle pixels.
bool InterpolateVisibilityTriangle(VisibilityTriangle t, uint4 id, float2 pixel, uint2 extent,
                                  out PSInput3D input, out float3 bary)
{
    input = (PSInput3D)0;
    bary = -1;
    const float2 p = pixel / float2(extent) * float2(2, -2) + float2(-1, 1);
    bary.y = Cross2(p - t.pa, t.pc - t.pa) / t.determinant;
    bary.z = Cross2(t.pb - t.pa, p - t.pa) / t.determinant;
    bary.x = 1 - bary.y - bary.z;
    float depth = dot(bary, float3(t.ca.z / t.ca.w, t.cb.z / t.cb.w, t.cc.z / t.cc.w));
    float3 weights = bary / float3(t.ca.w, t.cb.w, t.cc.w);
    float sum = weights.x + weights.y + weights.z;
    if (abs(sum) < 1e-9)
    {
        return false;
    }
    weights /= sum;
    input.Position = float4(pixel, saturate(depth), 1);
    input.WorldPos = t.wa.xyz * weights.x + t.wb.xyz * weights.y + t.wc.xyz * weights.z;
    input.ViewPos = mul(float4(input.WorldPos, 1), View).xyz;
    input.Normal = normalize(mul(t.a.N * weights.x + t.b.N * weights.y + t.c.N * weights.z, t.worldNormal));
    input.TexCoord = t.a.U * weights.x + t.b.U * weights.y + t.c.U * weights.z;
    input.Diffuse = t.a.C * weights.x + t.b.C * weights.y + t.c.C * weights.z;
    input.CameraPos = CameraPos;
    input.InstanceID = id.x;
    return all(isfinite(input.WorldPos)) && all(isfinite(input.TexCoord));
}

bool ReconstructWithBarycentrics(uint4 id, float2 pixel, uint2 extent, out PSInput3D input, out float3 bary)
{
    input = (PSInput3D)0;
    bary = -1;
    VisibilityTriangle t;
    if (!PrepareVisibilityTriangle(id, t))
        return false;
    return InterpolateVisibilityTriangle(t, id, pixel, extent, input, bary);
}

bool Reconstruct(uint4 id, float2 pixel, uint2 extent, out PSInput3D input)
{
    float3 bary;
    return ReconstructWithBarycentrics(id, pixel, extent, input, bary);
}

void ReconstructGradientPair(uint4 id, float2 pixel, uint2 extent,
                             out PSInput3D x, out PSInput3D y, out bool vx, out bool vy)
{
    x = (PSInput3D)0; y = (PSInput3D)0;
    vx = false; vy = false;
    VisibilityTriangle t;
    [branch] if (PrepareVisibilityTriangle(id, t))
    {
        float3 bary;
        vx = InterpolateVisibilityTriangle(t, id, pixel + float2(1, 0), extent, x, bary);
        vy = InterpolateVisibilityTriangle(t, id, pixel + float2(0, 1), extent, y, bary);
    }
}

#if GEOMETRIC_SPECULAR_AA
void PrepareVisibilityMaterialGradients(PSInput3D input, uint4 id, uint2 extent)
{
    PSInput3D x, y;
    bool vx, vy;
    ReconstructGradientPair(id, input.Position.xy, extent, x, y, vx, vy);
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
    PSInput3D x, y;
    bool vx, vy;
    ReconstructGradientPair(id, input.Position.xy, extent, x, y, vx, vy);
    VisibilityUvDx = vx ? x.TexCoord - input.TexCoord : 0;
    VisibilityUvDy = vy ? y.TexCoord - input.TexCoord : 0;
    VisibilityWorldDx = vx ? x.WorldPos - input.WorldPos : 0;
    VisibilityWorldDy = vy ? y.WorldPos - input.WorldPos : 0;
#endif
    return EvaluateMaterial(input, (id.w & 1u) != 0);
}
#endif
