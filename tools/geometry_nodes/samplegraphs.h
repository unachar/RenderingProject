#pragma once
// サンプルグラフを組み立てて JSON にする。できあがるのは普通のグラフ文書で、エディターから自由に編集できる
#include "../../source/geometrynodes/graphbuilder.h"

namespace GeoTool
{
    struct Sample
    {
        const char* File;  // asset/geometry/<File>.geograph
        const char* Title;
        GeoNodes::Document (*Build)();
        float Yaw, Pitch, Margin; // プレビューの視点
    };
    const std::vector<Sample>& Samples();
}
