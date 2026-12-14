#pragma once

// モデルのバッファとベイク形式で共有するモード定義。輪郭線の生成処理は読み込み側だけで使う。
static constexpr int kToonOutlineModeCount = 4;

enum class ToonOutlineMeshMode : int
{
    Balanced = 0,
    Boundary = 1,
    HardEdge = 2,
    Clean = 3,
};
