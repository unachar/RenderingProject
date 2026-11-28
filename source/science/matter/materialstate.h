#pragma once

#include "substancedatabase.h"

namespace Science
{
    // ある場所・時刻の物質の状態。物性値（ScientificMaterial）とは分け、時間とともに変わる量だけを持つ。
    struct MaterialState
    {
        double TemperatureKelvin = 293.15;
        double PressurePascals = 101325.0;
        // 融解・凝固の途中なら 0〜1。融点を持たない物質は常に 0。
        double LiquidFraction = 0.0;
        // 表面の反応生成物（酸化膜・さび）の厚さ [m]
        double SurfaceLayerMeters = 0.0;

        MaterialPhase Phase() const
        {
            if (LiquidFraction <= 0.0)
            {
                return MaterialPhase::Solid;
            }
            return MaterialPhase::Liquid;
        }
    };
}
