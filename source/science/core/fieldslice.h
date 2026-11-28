#pragma once

#include <algorithm>
#include <string>
#include <vector>

namespace Science
{
    // 可視化用に切り出した 2 次元の値（主スレッドで作るコピー）。行優先で x が最も速い。
    struct FieldSlice
    {
        std::string Name;
        std::string Unit;
        int Width = 0;
        int Height = 0;
        std::vector<float> Values;
        // 色の範囲を固定したいとき（温度の 0 °C など）に使う。どちらも 0 なら値の最小・最大を使う。
        float FixedMinimum = 0.0f;
        float FixedMaximum = 0.0f;
        // 正負で色を分ける量（電場など）
        bool Signed = false;

        float At(int x, int y) const
        {
            return Values[static_cast<size_t>(y) * Width + x];
        }
        void Range(float& minimum, float& maximum) const
        {
            if (FixedMaximum > FixedMinimum)
            {
                minimum = FixedMinimum;
                maximum = FixedMaximum;
                return;
            }
            minimum = 0.0f;
            maximum = 0.0f;
            if (Values.empty())
            {
                return;
            }
            const auto [low, high] = std::minmax_element(Values.begin(), Values.end());
            minimum = *low;
            maximum = *high;
            if (Signed)
            {
                const float extent = std::max(std::abs(minimum), std::abs(maximum));
                minimum = -extent;
                maximum = extent;
            }
        }
    };
}
