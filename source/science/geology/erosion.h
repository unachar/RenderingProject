#pragma once

#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"

#include <vector>

namespace Science
{
    struct ErosionSettings
    {
        double CellMeters = 1.0;
        // 熱侵食：安息角を超えた斜面の土が崩れて低い側へ移る
        double TalusAngleDegrees = 33.0; // 乾いた砂の安息角の代表値
        double ThermalRate = 0.5;        // 1 回で超過分のどれだけを動かすか（0..0.5）
        // 水による侵食（グリッド上の簡略な流水モデル）
        double RainMetersPerStep = 0.002;
        double EvaporationFraction = 0.02;  // 1 回で水深のこの割合が蒸発する
        double SedimentCapacity = 0.05;     // 運搬能力 C = K × 流量 × 勾配
        double ErosionFraction = 0.3;       // 運搬能力との差のうち、1 回で削る割合
        double DepositionFraction = 0.3;    // 運搬能力を超えた分のうち、1 回で積もらせる割合
    };

    // 高さ場の地形侵食。境界は閉じている（外へ物質が出ない）ので、地形 + 浮遊土砂の体積は保存する。
    class TerrainErosion
    {
    public:
        TerrainErosion() = default;
        TerrainErosion(int width, int height, double cellMeters);

        void SetHeight(int x, int y, double meters);
        double Height(int x, int y) const
        {
            return m_Height[Index(x, y)];
        }
        int Width() const
        {
            return m_Width;
        }
        int Depth() const
        {
            return m_Depth;
        }

        void ThermalStep(const ErosionSettings& settings);
        void HydraulicStep(const ErosionSettings& settings);
        // 浮遊している土砂をすべてその場に積もらせ、水を消す（表示の前や検証で使う）
        void Settle();

        double TotalVolume() const;   // 地形 + 浮遊土砂 [m³]
        double MaxSlopeDegrees() const;
        FieldSlice HeightSlice() const;
        FieldSlice WaterSlice() const;

    private:
        size_t Index(int x, int y) const
        {
            return static_cast<size_t>(y) * m_Width + x;
        }

        int m_Width = 0;
        int m_Depth = 0;
        double m_CellMeters = 1.0;
        std::vector<double> m_Height;   // 地形 [m]
        std::vector<double> m_Water;    // 水深 [m]
        std::vector<double> m_Sediment; // 浮遊土砂（地形の高さに換算）[m]
        std::vector<double> m_Delta, m_WaterDelta, m_SedimentDelta;
    };

    //  1. 熱侵食・水による侵食での体積（地形 + 土砂）の保存
    //  2. 熱侵食を続けると、最大斜面が安息角に近づく
    //  3. 平らな地形は雨が降っても削られない
    ValidationReport RunErosionValidation();
}
