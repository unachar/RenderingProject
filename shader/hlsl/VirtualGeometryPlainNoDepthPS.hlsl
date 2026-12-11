// VirtualGeometryPlainPS の深度を出力しない版（POM の無いマテリアル用。早期深度テストと VRS が効く）。
#define MG_GRAPH_DISABLED
#define VIRTUAL_GEOMETRY_NO_DEPTH_EXPORT
#include "VirtualGeometryOpaquePS.hlsl"
