#pragma once

#include "thermochemistry.h"
#include "science/core/validationreport.h"

namespace Science
{
    // Arrhenius 型の速度定数 k = A T^b exp(−Eₐ / (R T))
    struct ArrheniusRate
    {
        double PreExponential = 0.0; // A（反応の単位系に合わせる）
        double TemperatureExponent = 0.0;
        double ActivationEnergy = 0.0; // J/mol

        double Evaluate(double temperatureKelvin) const;
    };

    // メタン–空気の 1 段総括反応 CH₄ + 2 O₂ → CO₂ + 2 H₂O（Westbrook & Dryer 1981, Table 2）。
    // ω = A exp(−Eₐ/RT) [CH₄]^−0.3 [O₂]^1.3 [mol/(cm³·s)]、A = 1.3e8、Eₐ = 48.4 kcal/mol。
    // 濃度の次数の和が 1 なので A は単位系によらず 1/s として扱える。
    // 断熱・定圧の均一反応器で、反応の進行度 ξ [mol] を進め、温度はエンタルピーの保存から求める。
    class CombustionReactor
    {
    public:
        struct State
        {
            SpeciesAmounts Moles{};        // 1 kg あたり [mol]
            double TemperatureKelvin = 0.0;
            double PressurePascals = 101325.0;
            double Progress = 0.0;         // 反応の進行度 ξ [mol/kg]
            double TimeSeconds = 0.0;
        };

        // 当量比 φ の CH₄ と空気（O₂ + 3.76 N₂）、初期温度
        void Reset(double equivalenceRatio, double temperatureKelvin, double pressurePascals);
        // seconds だけ進める。刻みは発熱の速さに合わせて自動で分割する。
        void Advance(double seconds);

        const State& Current() const
        {
            return m_State;
        }
        double MaxProgress() const
        {
            return m_MaxProgress;
        }
        double Enthalpy() const
        {
            return m_Enthalpy;
        }
        // 温度が初期値から 400 K 上がった時刻（着火遅れ）。未着火なら負。
        double IgnitionDelaySeconds() const
        {
            return m_IgnitionDelay;
        }
        double ReactionRate(double progress, double temperatureKelvin) const; // dξ/dt [mol/(kg·s)]
        double MoleFraction(GasSpecies species) const;

        static ArrheniusRate GlobalMethaneRate();

    private:
        SpeciesAmounts AmountsAt(double progress) const;

        State m_State;
        SpeciesAmounts m_Initial{};
        double m_MaxProgress = 0.0;
        double m_Enthalpy = 0.0; // 断熱・定圧で保存される全エンタルピー [J/kg]
        double m_InitialTemperature = 0.0;
        double m_IgnitionDelay = -1.0;
    };

    //  1. 量論比の断熱火炎温度（完全燃焼、解離なし）と文献値
    //  2. 反応器の最終温度と、エンタルピー保存から直接求めた断熱火炎温度
    //  3. 元素（C, H, O, N）の保存
    ValidationReport RunCombustionValidation();
}
