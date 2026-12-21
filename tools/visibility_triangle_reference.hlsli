// Old reconstruction for the software GPU differential fixture.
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


void ReconstructGradientPair(uint4 id,float2 p,uint2 extent,
                             out PSInput3D x,out PSInput3D y,out bool vx,out bool vy)
{
    vx = Reconstruct(id,p+float2(1,0),extent,x);
    vy = Reconstruct(id,p+float2(0,1),extent,y);
}
