// Nanite の不透明 GBuffer：マテリアルグラフ（描画時評価・超解像のリアルタイム計算）を持たないマテリアル用。
// グラフの VM インタープリターを含めないので、レジスターが少なく済み、同時に動く波が増える。
// MeshShaderRenderer が、グラフの無いマテリアルのビンだけをこの PS で描く（GpuScene::PlainMaterials）。
#define MG_GRAPH_DISABLED
#include "VirtualGeometryOpaquePS.hlsl"
