#ifndef CLUSTER_PRIMITIVE_INCLUDED
#define CLUSTER_PRIMITIVE_INCLUDED
// RT Clusters（クラスター BLAS）のヒットから、元のインデックスバッファでの三角形番号を求める。
// クラスター BLAS の PrimitiveIndex はクラスター内の番号なので、CPU（raytracing.cpp の kClusterGeometryTableBit）が
// クラスターの GeometryIndex（24bit）に戻し方を入れている。GeometryIndex はどの SM の RayQuery でも読める。
//   0..0x7FFFFF       : クラスターの先頭三角形番号。通常の BLAS は GeometryIndex = 0 なので primitive がそのまま返る
//   0x800000 | slot   : CLAS キャッシュ。インデックスバッファのリソース先頭（索引の前、オフセット 0）にある表の
//                       slot 番目が先頭三角形番号（VG のレイ用メッシュだけが使う：raytracing.cpp の StreamedRayArena）
#define CLUSTER_GEOMETRY_TABLE_BIT 0x800000u
#define CLUSTER_GEOMETRY_VALUE_MASK 0x7FFFFFu

uint ResolveClusterPrimitive(ByteAddressBuffer indices, uint geometryIndex, uint primitive)
{
    if ((geometryIndex & CLUSTER_GEOMETRY_TABLE_BIT) == 0)
    {
        return geometryIndex + primitive;
    }
    return indices.Load((geometryIndex & CLUSTER_GEOMETRY_VALUE_MASK) * 4u) + primitive;
}
#endif
