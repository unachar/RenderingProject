// インスタンス描画（InstancingSystem）の GPU カリング + LOD 選択 + インポスター置き換え。
// CPU は候補を並べるだけで、視錐台・LOD・インポスター切替の判定はすべてここで行う。
struct InstanceInput
{
    row_major float4x4 World;
    float4 LocalCenter;
    float4 LocalExtents;
    float4 LodDistances; // x: LOD1, y: LOD2, z: 視錐台カリング有効
    float4 Impostor;     // xyz: モデルのローカル中心, w: 切替距離（0 = インポスターなし）
    uint4 ImpostorInfo;  // x: グループ, y: 出力先頭, z: グループ容量, w: 有効
};

struct InstanceTransform
{
    row_major float4x4 World;
};

StructuredBuffer<InstanceInput> CandidateInstances : register(t0);
RWStructuredBuffer<InstanceTransform> Lod0Instances : register(u0);
RWStructuredBuffer<InstanceTransform> Lod1Instances : register(u1);
RWStructuredBuffer<InstanceTransform> Lod2Instances : register(u2);
RWByteAddressBuffer LodCounts : register(u3);
RWStructuredBuffer<InstanceTransform> ImpostorInstances : register(u4);
RWByteAddressBuffer ImpostorArgs : register(u5);

cbuffer CullLodConstants : register(b0)
{
    float4 FrustumPlanes[6];
    float4 CameraPosition;
    uint CandidateCount;
    uint AvailableLodCount;
    uint EnableFrustumCulling;
    uint MinimumLod;
    uint OutputBase;
    uint CountOffset; // バイト
    uint EnableImpostor;
    uint Padding0;
};

groupshared uint s_LodGroupCounts[3];
groupshared uint s_LodGroupBases[3];

[numthreads(64, 1, 1)]
void main(uint3 dispatchThreadId : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
    if (groupIndex < 3u)
    {
        s_LodGroupCounts[groupIndex] = 0u;
        s_LodGroupBases[groupIndex] = 0u;
    }
    GroupMemoryBarrierWithGroupSync();

    const uint index = dispatchThreadId.x;
    bool emitMesh = false;
    uint selectedLod = 0u;
    uint localOffset = 0u;
    InstanceTransform output;
    output.World = (row_major float4x4)0;

    if (index < CandidateCount)
    {
        const InstanceInput instance = CandidateInstances[index];
        bool culled = false;

        if (EnableFrustumCulling != 0u && instance.LodDistances.z >= 0.5f)
        {
            const float3 worldCenter = mul(float4(instance.LocalCenter.xyz, 1.0f), instance.World).xyz;
            const float scaleXSq = dot(instance.World[0].xyz, instance.World[0].xyz);
            const float scaleYSq = dot(instance.World[1].xyz, instance.World[1].xyz);
            const float scaleZSq = dot(instance.World[2].xyz, instance.World[2].xyz);
            // 親の非一様スケールと子の回転で軸が直交しない場合、最大軸長だけでは球が小さくなる。
            // Gram 行列の最大絶対行和で伸び率の二乗を上から抑える。直交時は従来の値と一致する。
            const float xy = abs(dot(instance.World[0].xyz, instance.World[1].xyz));
            const float xz = abs(dot(instance.World[0].xyz, instance.World[2].xyz));
            const float yz = abs(dot(instance.World[1].xyz, instance.World[2].xyz));
            const float maxScaleSq = max(scaleXSq + xy + xz, max(scaleYSq + xy + yz, scaleZSq + xz + yz));
            const float worldRadius = sqrt(dot(instance.LocalExtents.xyz, instance.LocalExtents.xyz) * maxScaleSq);
            const float4 worldCenter4 = float4(worldCenter, 1.0f);
            const float negativeRadius = -worldRadius;

            [unroll] for (uint planeIndex = 0u; planeIndex < 6u; ++planeIndex)
            {
                if (dot(worldCenter4, FrustumPlanes[planeIndex]) < negativeRadius)
                {
                    culled = true;
                    break;
                }
            }
        }

        if (!culled)
        {
            bool replacedByImpostor = false;
            // インポスター置き換え（メイン視点のみ。影パスでは EnableImpostor = 0 で常に実メッシュ）。
            if (EnableImpostor != 0u && instance.ImpostorInfo.w != 0u && instance.Impostor.w > 0.0f)
            {
                const float3 toCamera = mul(float4(instance.Impostor.xyz, 1.0f), instance.World).xyz - CameraPosition.xyz;
                if (dot(toCamera, toCamera) >= instance.Impostor.w * instance.Impostor.w)
                {
                    uint slot = 0u;
                    ImpostorArgs.InterlockedAdd(instance.ImpostorInfo.x * 16u + 4u, 1u, slot);
                    if (slot < instance.ImpostorInfo.z)
                    {
                        InstanceTransform impostor;
                        impostor.World = instance.World;
                        ImpostorInstances[instance.ImpostorInfo.y + slot] = impostor;
                    }
                    replacedByImpostor = true;
                }
            }

            if (!replacedByImpostor)
            {
                const float3 worldPosition = instance.World[3].xyz;
                const float3 cameraDelta = worldPosition - CameraPosition.xyz;
                const float distanceSq = dot(cameraDelta, cameraDelta);
                uint lod = 0u;
                if (AvailableLodCount > 2u &&
                    (instance.LodDistances.y <= 0.0f || distanceSq >= instance.LodDistances.y * instance.LodDistances.y))
                {
                    lod = 2u;
                }
                else if (AvailableLodCount > 1u &&
                         (instance.LodDistances.x <= 0.0f || distanceSq >= instance.LodDistances.x * instance.LodDistances.x))
                {
                    lod = 1u;
                }
                selectedLod = min(max(lod, MinimumLod), max(AvailableLodCount, 1u) - 1u);
                output.World = instance.World;
                emitMesh = true;
                InterlockedAdd(s_LodGroupCounts[selectedLod], 1u, localOffset);
            }
        }
    }

    GroupMemoryBarrierWithGroupSync();

    // Reserve one contiguous range per LOD per threadgroup to reduce global atomic traffic by up to 64x.
    if (groupIndex < 3u && s_LodGroupCounts[groupIndex] > 0u)
    {
        LodCounts.InterlockedAdd(CountOffset + groupIndex * 4u, s_LodGroupCounts[groupIndex], s_LodGroupBases[groupIndex]);
    }

    GroupMemoryBarrierWithGroupSync();

    if (emitMesh)
    {
        const uint destination = OutputBase + s_LodGroupBases[selectedLod] + localOffset;
        if (selectedLod == 0u)
        {
            Lod0Instances[destination] = output;
        }
        else if (selectedLod == 1u)
        {
            Lod1Instances[destination] = output;
        }
        else
        {
            Lod2Instances[destination] = output;
        }
    }
}
