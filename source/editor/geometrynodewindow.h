#pragma once
// ジオメトリノードのウィンドウ。編集画面（GeometryNodeEditor）をファイル・シーン・マテリアルとつなぐ
#include "ecs.h"
#include <filesystem>

namespace GeometryNodeWindow
{
    inline bool s_Visible = false;

    bool IsGraphFile(const std::filesystem::path& path); // .geograph
    void Draw();
    void Open(const std::filesystem::path& path);        // 未保存の変更があれば確認する
    void Create(const std::filesystem::path& path);
    EntityID Place(const std::filesystem::path& path);   // シーンに置いて選択する
    void DrawInspector(EntityID entity);                 // インスペクターの「ジオメトリグラフ」の中身
}
