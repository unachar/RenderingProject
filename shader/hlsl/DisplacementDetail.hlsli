#ifndef DISPLACEMENT_DETAIL_HLSLI
#define DISPLACEMENT_DETAIL_HLSLI

// ディスプレイスメントの「ピクセル単位の細部」。
// 頂点（細分化の格子）は高さマップを頂点間隔のミップで均した形と法線しか持てない。
// ここでは、ピクセルの大きさのミップの勾配から頂点間隔のミップの勾配を引いた「頂点で表せなかった残り」だけを
// 補間済みの頂点法線に足す（二重に傾けない）。近づくほどテクスチャの解像度ぶんまで陰影が細かくなり、
// 遠くでピクセルが頂点間隔より粗くなると残りが 0 になって自然に消える。
// 必要：common.hlsl（ConstantBuffer3D）、MaterialTextureHeap.hlsli、DisplacementHeight.hlsli

float3 ApplyDisplacementDetailNormal(float3 normal, float3 dpdx, float3 dpdy, float2 uv, float2 duvdx, float2 duvdy,
                                     SamplerState heightSampler)
{
    if (DisplacementDetail0.x < 0.0f || DisplacementDetail0.x >= 512.0f || DisplacementDetail0.y == 0.0f ||
        DisplacementDetail1.z <= 0.0f)
    {
        return normal;
    }
    Texture2D heightMap = LoadMaterialTexture((uint)DisplacementDetail0.x);
    uint width, height, mips;
    heightMap.GetDimensions(0, width, height, mips);
    const float2 size = float2(max(width, 1u), max(height, 1u));
    const float maxLod = (float)max(mips, 1u) - 1.0f;
    const float minLod = clamp(DisplacementDetail1.w, 0.0f, maxLod); // ストリーミングで読み込み済みのミップ
    const float2 footprintX = duvdx * size;
    const float2 footprintY = duvdy * size;
    const float fineLod = clamp(0.5f * log2(max(max(dot(footprintX, footprintX), dot(footprintY, footprintY)), 1e-8f)),
                                minLod, maxLod);
    // 頂点の間隔（UV）に相当するミップ。VertexDeformationCS の DisplacedNormal と同じ決め方
    const float vertexStep = max(DisplacementDetail1.y, 1e-7f);
    const float coarseLod = clamp(log2(max(vertexStep * max(size.x, size.y), 1.0f)), minLod, maxLod);
    // ピクセルが頂点間隔より粗い（遠景）なら頂点法線で十分。境目は 1 ミップかけて薄くする
    const float fade = saturate(coarseLod - fineLod);
    if (fade <= 0.0f)
    {
        return normal;
    }
    const bool worldContinuous = DisplacementDetail1.x > 0.5f;
    const float mean = worldContinuous ? DisplacementHeightMean(heightMap, heightSampler) : 0.5f;
    const float2 heightUv = uv + DisplacementDetail0.zw;
    const float2 fineDelta = exp2(fineLod) / size;
    const float2 coarseDelta = max(1.0f / size, float2(vertexStep, vertexStep));
    const float2 fine = DisplacementHeightGradient(heightMap, heightSampler, heightUv, fineDelta, fineLod,
                                                   worldContinuous, mean);
    const float2 coarse = DisplacementHeightGradient(heightMap, heightSampler, heightUv, coarseDelta, coarseLod,
                                                     worldContinuous, mean);
    // 高さはローカルの長さ。ワールドの拡大率（体積の 3 乗根）で近似して合わせる
    const float worldScale = pow(max(abs(determinant((float3x3)World)), 1e-12f), 1.0f / 3.0f);
    const float2 dhduv = (fine - coarse) * (DisplacementDetail0.y * worldScale * DisplacementDetail1.z * fade);
    const float dhdx = dhduv.x * duvdx.x + dhduv.y * duvdx.y;
    const float dhdy = dhduv.x * duvdy.x + dhduv.y * duvdy.y;
    // Mikkelsen の surface gradient（接線不要、UV の鏡像にも対応）
    const float3 n = SafeNormalizeCommon(normal, float3(0.0f, 1.0f, 0.0f));
    const float3 r1 = cross(dpdy, n);
    const float3 r2 = cross(n, dpdx);
    const float det = dot(dpdx, r1);
    if (!(abs(det) > 1e-20f))
    {
        return normal;
    }
    const float3 result = n - (dhdx * r1 + dhdy * r2) / det;
    return dot(result, result) > 1e-12f ? normalize(result) : n;
}

#endif
