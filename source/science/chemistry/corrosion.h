#pragma once

#include "science/core/validationreport.h"

namespace Science
{
    // 大気腐食の環境（ISO 9223:2012 の入力）
    struct CorrosionEnvironment
    {
        double TemperatureCelsius = 15.0;
        double RelativeHumidityPercent = 70.0;
        double SulfurDioxideDeposition = 5.0; // P_d [mg/(m²·日)]
        double ChlorideDeposition = 3.0;      // S_d [mg/(m²·日)]
    };

    // 炭素鋼の大気腐食
    //  ISO 9223:2012 の線量応答関数（1 年目の腐食速度 r_corr [µm/年]）と、
    //  ISO 9224:2012 の長期の式 D = r_corr t^b（b = 0.523）。
    class AtmosphericCorrosion
    {
    public:
        static constexpr double SteelTimeExponent = 0.523;

        static double FirstYearRateMicrometers(const CorrosionEnvironment& environment);
        // 一定の環境で t 年後の侵食深さ [µm]
        static double DepthMicrometers(const CorrosionEnvironment& environment, double years);
        // 現在の侵食深さから years だけ進める。環境が途中で変わっても、同じ深さに達する「等価時間」から続ける。
        static double AdvanceDepth(double depthMicrometers, const CorrosionEnvironment& environment, double years);
    };

    // シリコンの熱酸化（Deal & Grove 1965, J. Appl. Phys. 36）：x² + A x = B (t + τ)。
    //  乾燥 O₂、(111) 面：B = 7.72e2 exp(−1.23 eV / kT) µm²/h、B/A = 6.23e6 exp(−2.0 eV / kT) µm/h。
    //  初期の自然酸化膜 25 nm を τ で表す（乾燥酸化の初期の速い成長は線形・放物線則に乗らないため）。
    class ThermalOxidation
    {
    public:
        struct Coefficients
        {
            double Parabolic = 0.0; // B [µm²/h]
            double Linear = 0.0;    // B/A [µm/h]
            double A() const
            {
                return Parabolic / Linear;
            }
        };

        static Coefficients DryOxygen(double temperatureKelvin);
        // 厚さ x0 から hours 時間後の厚さ [µm]
        static double Thickness(double initialMicrometers, double temperatureKelvin, double hours);
    };

    //  1. ISO 9223 の温度項 f_St が 10 °C で連続
    //  2. ISO 9224 の 1 年後の深さ = 1 年目の速度
    //  3. 環境一定で少しずつ進めた深さと閉形式
    //  4. Deal–Grove の 1000 °C 乾燥酸化の B, A と文献の表（Deal & Grove 1965, Table I）
    //  5. 酸化の刻み積分と閉形式
    ValidationReport RunCorrosionValidation();
}
