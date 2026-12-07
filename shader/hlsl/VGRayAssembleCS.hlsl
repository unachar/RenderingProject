// VG ストリーミングのレイ用メッシュを GPU で組み立てる（Raytracing の BuildStreamedRayMesh）。
// 常駐ページ（GeometryPages）から選んだクラスターを読み、次の 3 つを書く。
//   OutVertices  : StaticModelVertex（48 バイト：位置・法線・UV・色）。反射 / GI / ガラス / 影と通常 BLAS が読む
//   OutIndices   : 32bit インデックス（クラスターの頂点を連結した通し番号）
//   OutPositions : 三角形順に展開した位置（float3 × 3 / 三角形）。クラスター BLAS（CLAS）の構築入力
// 1 グループ = 1 クラスター。CPU 版（AppendVirtualGeometryCluster + WriteExpandedClusterInputs）と同じ結果になる。
// 出力はアリーナ（raytracing.cpp の StreamedRayArena）で、変わったクラスターのジョブだけを流す（差分更新）。
// OutIndices の書き込み先は索引部分の先頭（ルート UAV のアドレス = 変換表の後ろ）からの位置。
#include "VGGeometryDecode.hlsli"

struct RayAssembleJob
{
    uint Slot;           // ページのプールスロット（GeometryPages の番号）
    uint VertexOffset;   // ページ内の頂点（符号化クラスターはクラスターヘッダー）の位置
    uint TriangleOffset; // ページ内の三角形（非符号化クラスターのみ）の位置
    uint Flags;          // 0x10000 = 符号化（VGC1）、0x2 = 消去（外れたクラスターの三角形を縮退させる）
    uint VertexCount;
    uint TriangleCount;
    uint OutputVertex;   // 出力の先頭頂点
    uint OutputTriangle; // 出力の先頭三角形
};

cbuffer Constants : register(b0)
{
    uint JobCount;
    uint WritePositions; // 0 = クラスター BLAS を使わない設定：展開位置（OutPositions）を書かない
};

StructuredBuffer<RayAssembleJob> Jobs : register(t0);
ByteAddressBuffer GeometryPages[16384] : register(t0, space2);
RWByteAddressBuffer OutVertices : register(u0);
RWByteAddressBuffer OutIndices : register(u1);
RWByteAddressBuffer OutPositions : register(u2);

#define VG_ENCODED_CLUSTER 0x10000u
#define VG_CLEAR_JOB 0x2u
#define VG_VERTEX_STRIDE 48u

float3 AssemblePosition(ByteAddressBuffer page, RayAssembleJob job, uint vertex)
{
    if ((job.Flags & VG_ENCODED_CLUSTER) != 0)
    {
        return VGDecodePosition(page, job.VertexOffset, vertex);
    }
    return asfloat(page.Load3(job.VertexOffset + vertex * VG_VERTEX_STRIDE));
}

uint3 AssembleTriangle(ByteAddressBuffer page, RayAssembleJob job, uint triangleIndex)
{
    if ((job.Flags & VG_ENCODED_CLUSTER) != 0)
    {
        return VGLoadTriangle(page, job.VertexOffset, triangleIndex);
    }
    uint address = job.TriangleOffset + triangleIndex * 3u;
    return uint3(VGLoadU8(page, address), VGLoadU8(page, address + 1u), VGLoadU8(page, address + 2u));
}

[numthreads(64, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex)
{
    if (group.x >= JobCount)
    {
        return;
    }
    RayAssembleJob job = Jobs[group.x];
    if ((job.Flags & VG_CLEAR_JOB) != 0)
    {
        // 差分更新でメッシュから外れたクラスター：三角形を縮退（0, 0, 0）にして当たらなくする。
        // 頂点と展開位置はそのまま（クラスター BLAS は生きているクラスターしか参照しない）。
        for (uint cleared = thread; cleared < job.TriangleCount; cleared += 64u)
        {
            OutIndices.Store3((job.OutputTriangle + cleared) * 12u, uint3(0, 0, 0));
        }
        return;
    }
    ByteAddressBuffer page = GeometryPages[NonUniformResourceIndex(job.Slot)];

    for (uint vertex = thread; vertex < job.VertexCount; vertex += 64u)
    {
        uint output = (job.OutputVertex + vertex) * VG_VERTEX_STRIDE;
        if ((job.Flags & VG_ENCODED_CLUSTER) != 0)
        {
            float3 position = VGDecodePosition(page, job.VertexOffset, vertex);
            float3 normal = VGDecodeNormal(page, job.VertexOffset, vertex);
            float2 uv = VGDecodeTexcoord(page, job.VertexOffset, vertex, 0);
            float4 color = VGDecodeColor(page, job.VertexOffset, vertex);
            OutVertices.Store3(output, asuint(position));
            OutVertices.Store3(output + 12u, asuint(normal));
            OutVertices.Store2(output + 24u, asuint(uv));
            OutVertices.Store4(output + 32u, asuint(color));
        }
        else
        {
            uint source = job.VertexOffset + vertex * VG_VERTEX_STRIDE;
            OutVertices.Store4(output, page.Load4(source));
            OutVertices.Store4(output + 16u, page.Load4(source + 16u));
            OutVertices.Store4(output + 32u, page.Load4(source + 32u));
        }
    }

    for (uint triangleIndex = thread; triangleIndex < job.TriangleCount; triangleIndex += 64u)
    {
        uint3 local = min(AssembleTriangle(page, job, triangleIndex), max(job.VertexCount, 1u) - 1u);
        uint outputTriangle = job.OutputTriangle + triangleIndex;
        OutIndices.Store3(outputTriangle * 12u, local + job.OutputVertex);
        if (WritePositions == 0)
        {
            continue;
        }
        [unroll] for (uint corner = 0; corner < 3; ++corner)
        {
            OutPositions.Store3((outputTriangle * 3u + corner) * 12u, asuint(AssemblePosition(page, job, local[corner])));
        }
    }
}
