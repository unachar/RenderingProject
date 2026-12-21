// Frozen pre-empty-wave Pack; current resource/constant declarations are reused.
[numthreads(8, 8, 1)] void Pack(uint3 id : SV_DispatchThreadID) {
    if (any(id.xy >= ExtentFlags.xy))
    {
        return;
    }
    uint index = id.x + id.y * ExtentFlags.x;
    uint plane = ExtentFlags.x * ExtentFlags.y;
    bool surface = SceneDepth.Load(int3(id.xy, 0)) > 0.0f;
    float3 radiance = NoisyRadiance.Load(int3(id.xy, 0)).rgb;
    if (ExtentFlags.z != 0)
    {
        float y = radiance.x;
        float co = radiance.y;
        float cg = radiance.z;
        radiance = float3(y + co - cg, y + cg, y - co - cg);
    }
    if (!all(isfinite(radiance)) || !surface)
    {
        radiance = 0;
    }
    float3 normal = SceneNormal.Load(int3(id.xy, 0)).xyz * 2 - 1;
    if (!surface || dot(normal, normal) < 0.000001f)
    {
        normal = float3(0, 0, -1);
    }
    normal = mul(float4(normalize(normal), 0), WorldToView).xyz;
    normal.z = -normal.z; // D3D の左手系ビューから、OptiX のカメラ空間ガイドへ変換する。
    SharedOutput[index] = float4(max(radiance, 0), 1);
    SharedOutput[plane + index] = float4(normal, 0);
    // これらの信号は、受光側マテリアルの変調前の入射放射輝度と放射照度。
    // 中立なアルベドで、受光側のテクスチャが GI に焼き付くのを避ける。
    float albedo = surface ? 1.0f : 0.0f;
    SharedOutput[2 * plane + index] = float4(albedo, albedo, albedo, 1);
}
