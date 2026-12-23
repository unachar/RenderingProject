#pragma once
// プロファイラーと Render Graph のウィンドウ。計測結果を集めて、表示（profilerview / rendergraphview）へ渡す
namespace EditorProfiler
{
    inline bool s_Visible = false;
    inline bool s_GraphVisible = false;
    void Draw();
    void DrawGraph();
}
