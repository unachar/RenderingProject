#pragma once
// GeometrySet のバイナリ保存（Bake ノード）と OBJ 書き出し。
#include "geometryset.h"

namespace GeoNodes
{
    // SDF は式のまま保存できないため対象外（SDF to Mesh を先に通す）。書き込みは一時ファイル経由で置き換える
    bool SaveGeometry(const std::string& path, const GeometrySet& geometry, std::string& error);
    bool LoadGeometry(const std::string& path, GeometrySet& geometry, std::string& error);
    bool ExportObj(const std::string& path, const GeometrySet& geometry, std::string& error);
}
