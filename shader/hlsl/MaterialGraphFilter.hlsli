#ifndef MATERIAL_GRAPH_FILTER_INCLUDED
#define MATERIAL_GRAPH_FILTER_INCLUDED
// =====================================================================================================
// マテリアルごとの専用シェーダー（MaterialGraphSpecialization）の描画の振り分け
//  GPU 駆動（頂点シェーダー）とメッシュレット（メッシュシェーダー）は、全マテリアルを 1 回の ExecuteIndirect で描く。
//  専用 PSO を使うフレームは同じ引数で複数回描き、形状シェーダーがインスタンスのマテリアルで振り分ける。
//   filter = 0 ：汎用パス。専用 PSO のあるマテリアル（mask のビットが立ったプログラム番号）を描かない
//   filter = n ：プログラム番号 n のマテリアルだけを描く（その専用 PSO）
//  プログラム番号は MaterialGraphProgramSlot（MaterialGraphVM.hlsli）と同じ：Surface.z > 0.5 のとき Textures.w の bit 16-25
// =====================================================================================================
uint MaterialGraphFilterSlot(ByteAddressBuffer materials, uint material)
{
    const uint base = material * GPU_SCENE_MATERIAL_STRIDE + 64u; // ShadingParameters
    const float surfaceZ = asfloat(materials.Load(base + 147u * 16u + 8u));
    const uint textures = materials.Load(base + 149u * 16u + 12u);
    return surfaceZ > 0.5f ? ((textures >> 16u) & 1023u) : 0u;
}

bool MaterialGraphFilterAccept(ByteAddressBuffer mask, ByteAddressBuffer materials, uint material, uint filter)
{
    const uint slot = MaterialGraphFilterSlot(materials, material);
    const bool specialized = slot != 0u && ((mask.Load((slot >> 5u) * 4u) >> (slot & 31u)) & 1u) != 0u;
    return filter == 0u ? !specialized : (specialized && slot == filter);
}
#endif
