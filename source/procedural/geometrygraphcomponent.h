#pragma once
// Geometry Graph（.geograph）をオブジェクトに付けるコンポーネント。
// 生成した形状は実行時だけの子エンティティに置き、シーンにはアセットのパスと変更した値だけを保存する
#include <array>
#include <cstdint>
#include <string>
#include <vector>

struct GeometryGraphParameter // グラフの公開パラメーターのうち、このオブジェクトで変えた値
{
    std::string Id;
    std::array<float, 4> Number{0, 0, 0, 1};
    std::string Text;
};

struct GeometryGraphComponent
{
    std::string AssetPath;
    std::vector<GeometryGraphParameter> Parameters;
    bool Enabled = true;
    bool Animate = false; // Scene Time / Simulation を使うグラフを、時間とともに評価し直す
    float TimeScale = 1.0f;
    bool CastShadow = true;
};
