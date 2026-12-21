// Reference shadow-candidate evaluator from before the closed backface attribute-demand change.
bool RayShadowEvaluateCandidate(uint instance, uint geometryIndex, uint primitive, float2 bary, float3 direction,
                                uint modes, inout float3 transmittance)
{
    if (instance >= RSM_INSTANCE_COUNT)
    {
        return false;
    }
    const float4 extra = RSM_MESHES[instance].OpticalExtra;
    const uint packed = (uint)round(max(extra.w, 0.0f));
    const uint mode = packed & 3u;
    const bool twoSided = (packed & 4u) != 0u;
    if (mode == RAY_SHADOW_MODE_ALPHA_TEST)
    {
        if ((modes & RAY_SHADOW_EVALUATE_ALPHA_TEST) == 0u)
        {
            return false;
        }
    }
    else if (mode == RAY_SHADOW_MODE_TRANSMITTANCE)
    {
        if ((modes & RAY_SHADOW_EVALUATE_TRANSMITTANCE) == 0u)
        {
            return false;
        }
    }
    else
    {
        // 想定外（マスク 0x08 は 2 / 3 だけに付く）：アルファテストを評価するレイでは不透明として扱う
        return (modes & RAY_SHADOW_EVALUATE_ALPHA_TEST) != 0u;
    }

    const uint4 layout = RSM_MESHES[instance].Layout;
    const uint4 flags = RSM_MESHES[instance].Flags;
    primitive = ResolveClusterPrimitive(RSM_INDICES[NonUniformResourceIndex(instance)], geometryIndex, primitive);
    if (primitive >= flags.z || layout.x < 12)
    {
        return false;
    }
    // アルファテストには法線は不要。テクスチャがなければ UV も使わない。
    const bool needNormal = mode == RAY_SHADOW_MODE_TRANSMITTANCE && layout.x >= 24;
    const bool needUv = flags.y != 0u && layout.x >= 32;
    float2 uv = 0.0f;
    float3 objectNormal = 0.0f;
    [branch] if (needNormal || needUv)
    {
        const float3 weights = float3(1.0f - bary.x - bary.y, bary.x, bary.y);
        const uint3 offsets = layout.z + RayShadowTriangleIndices(instance, primitive, layout) * layout.x;
        if (needNormal)
        {
            [unroll] for (uint corner = 0; corner < 3; ++corner)
            {
                objectNormal += asfloat(RSM_VERTICES[NonUniformResourceIndex(instance)].Load3(offsets[corner] + 12)) *
                                weights[corner];
            }
        }
        if (needUv)
        {
            [unroll] for (uint corner = 0; corner < 3; ++corner)
            {
                uv += asfloat(RSM_VERTICES[NonUniformResourceIndex(instance)].Load2(offsets[corner] + 24)) *
                      weights[corner];
            }
        }
    }

    // 不透明度 = ベースカラーのアルファ（マテリアルの Alpha 込み）× テクスチャのアルファ（ShadowMapPS と同じ）
    float4 color = RSM_MESHES[instance].BaseColor;
    if (flags.y != 0u)
    {
        color *= RayShadowLoadTexture(instance, uv);
    }
    const float opacity = saturate(color.a);
    if (mode == RAY_SHADOW_MODE_ALPHA_TEST)
    {
        return opacity >= max(extra.z, 1.0f / 255.0f);
    }

    // ---- 透過率（ShadowTransmissionPS と同じ式：入射面 1 枚で、出口の界面も含めた板として扱う）
    if (opacity < 1.0f / 255.0f)
    {
        return false;
    }
    float cosIncident = 1.0f;
    if (dot(objectNormal, objectNormal) > 1e-12f)
    {
        const float3 worldNormal = mul(float4(objectNormal, 0.0f), RSM_MESHES[instance].NormalToWorld).xyz;
        const float lengthSquared = dot(worldNormal, worldNormal);
        if (lengthSquared > 1e-12f)
        {
            cosIncident = dot(worldNormal * rsqrt(lengthSquared), direction);
            // 閉じた物体はライト側を向く面だけを数える（裏面まで掛けると二重に減衰する）。両面 / 薄板は両方
            if (!twoSided && cosIncident < 0.0f)
            {
                return false;
            }
        }
    }
    const float4 optical = RSM_MESHES[instance].Optical;
    const float4 absorption = RSM_MESHES[instance].Absorption;
    transmittance *= GlassShadowTransmission(color.rgb, opacity, cosIncident, optical.x, optical.y, optical.w,
                                             absorption.xyz, absorption.w);
    return false;
}
