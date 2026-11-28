#include "reactionkinetics.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double GasConstant = 8.314462618; // J/(mol·K)（CODATA 2018）
        constexpr double CaloriesToJoules = 4.184;
        // 化学量論係数 CH₄ + 2 O₂ → CO₂ + 2 H₂O（N₂ は不活性）
        constexpr double Stoichiometry[GasSpeciesCount] = {-1.0, -2.0, 0.0, 1.0, 2.0};
        constexpr double NitrogenPerOxygen = 3.76; // 空気の N₂/O₂ モル比
        constexpr double IgnitionRiseKelvin = 400.0;
        // 1 刻みで残りの進行度のこの割合までしか進めない（[CH₄]^−0.3 が燃え尽きる直前に発散するのを抑える）
        constexpr double MaxProgressFraction = 0.2;
        // 1 刻みでの温度上昇の上限 [K]
        constexpr double MaxTemperatureRise = 20.0;
    }

    double ArrheniusRate::Evaluate(double temperatureKelvin) const
    {
        return PreExponential * std::pow(temperatureKelvin, TemperatureExponent) *
               std::exp(-ActivationEnergy / (GasConstant * temperatureKelvin));
    }

    ArrheniusRate CombustionReactor::GlobalMethaneRate()
    {
        return {1.3e8, 0.0, 48.4e3 * CaloriesToJoules};
    }

    void CombustionReactor::Reset(double equivalenceRatio, double temperatureKelvin, double pressurePascals)
    {
        const double phi = std::clamp(equivalenceRatio, 0.05, 5.0);
        SpeciesAmounts moles{};
        moles[static_cast<size_t>(GasSpecies::Methane)] = 1.0;
        moles[static_cast<size_t>(GasSpecies::Oxygen)] = 2.0 / phi;
        moles[static_cast<size_t>(GasSpecies::Nitrogen)] = 2.0 / phi * NitrogenPerOxygen;
        double mass = 0.0;
        for (size_t index = 0; index < GasSpeciesCount; ++index)
        {
            mass += moles[index] * Thermochemistry::MolarMass(static_cast<GasSpecies>(index));
        }
        for (double& amount : moles)
        {
            amount /= mass; // 1 kg あたりにそろえる
        }
        m_Initial = moles;
        m_State = {};
        m_State.Moles = moles;
        m_State.TemperatureKelvin = temperatureKelvin;
        m_State.PressurePascals = pressurePascals;
        m_MaxProgress = std::min(moles[static_cast<size_t>(GasSpecies::Methane)],
                                 moles[static_cast<size_t>(GasSpecies::Oxygen)] / 2.0);
        m_Enthalpy = MixtureEnthalpy(moles, temperatureKelvin);
        m_InitialTemperature = temperatureKelvin;
        m_IgnitionDelay = -1.0;
    }

    SpeciesAmounts CombustionReactor::AmountsAt(double progress) const
    {
        SpeciesAmounts moles = m_Initial;
        for (size_t index = 0; index < GasSpeciesCount; ++index)
        {
            moles[index] = std::max(0.0, m_Initial[index] + Stoichiometry[index] * progress);
        }
        return moles;
    }

    double CombustionReactor::ReactionRate(double progress, double temperatureKelvin) const
    {
        const SpeciesAmounts moles = AmountsAt(progress);
        double total = 0.0;
        for (double amount : moles)
        {
            total += amount;
        }
        // 理想気体：モル濃度 c_i = n_i p / (n R T)。WD81 の単位 mol/cm³ に直す（1e-6）。
        const double molarDensity = m_State.PressurePascals / (GasConstant * temperatureKelvin) * 1.0e-6;
        const double methane = moles[static_cast<size_t>(GasSpecies::Methane)] / total * molarDensity;
        const double oxygen = moles[static_cast<size_t>(GasSpecies::Oxygen)] / total * molarDensity;
        if (methane <= 0.0 || oxygen <= 0.0)
        {
            return 0.0;
        }
        const double rate = GlobalMethaneRate().Evaluate(temperatureKelvin) * std::pow(methane, -0.3) * std::pow(oxygen, 1.3);
        // mol/(cm³·s) → 1 kg あたり：体積 V = n R T / p [m³/kg]
        const double volume = total * GasConstant * temperatureKelvin / m_State.PressurePascals;
        return rate * 1.0e6 * volume;
    }

    void CombustionReactor::Advance(double seconds)
    {
        double remaining = seconds;
        int guard = 0;
        while (remaining > 0.0 && guard++ < 100000)
        {
            const double left = m_MaxProgress - m_State.Progress;
            if (left <= m_MaxProgress * 1.0e-12)
            {
                m_State.TimeSeconds += remaining;
                break;
            }
            const double rate = ReactionRate(m_State.Progress, m_State.TemperatureKelvin);
            if (rate <= 0.0)
            {
                m_State.TimeSeconds += remaining;
                break;
            }
            // 刻み：残りの進行度の一部、かつ温度上昇が MaxTemperatureRise を超えない量
            const double heatRelease = -[&] {
                double reaction = 0.0;
                for (size_t index = 0; index < GasSpeciesCount; ++index)
                {
                    reaction += Stoichiometry[index] *
                                Thermochemistry::MolarEnthalpy(static_cast<GasSpecies>(index), m_State.TemperatureKelvin);
                }
                return reaction;
            }();
            double capacity = 0.0;
            for (size_t index = 0; index < GasSpeciesCount; ++index)
            {
                capacity += m_State.Moles[index] *
                            Thermochemistry::MolarHeatCapacity(static_cast<GasSpecies>(index), m_State.TemperatureKelvin);
            }
            const double progressLimit =
                std::min(MaxProgressFraction * left, MaxTemperatureRise * capacity / std::max(heatRelease, 1.0));
            const double step = std::min(remaining, progressLimit / rate);
            // 中点法：半刻み先の温度で速度を評価する
            const double half = std::min(m_State.Progress + 0.5 * rate * step, m_MaxProgress);
            const double halfTemperature = TemperatureFromEnthalpy(AmountsAt(half), m_Enthalpy, m_State.TemperatureKelvin);
            const double midRate = ReactionRate(half, halfTemperature);
            m_State.Progress = std::min(m_State.Progress + midRate * step, m_MaxProgress);
            m_State.Moles = AmountsAt(m_State.Progress);
            m_State.TemperatureKelvin = TemperatureFromEnthalpy(m_State.Moles, m_Enthalpy, m_State.TemperatureKelvin);
            m_State.TimeSeconds += step;
            remaining -= step;
            if (m_IgnitionDelay < 0.0 && m_State.TemperatureKelvin > m_InitialTemperature + IgnitionRiseKelvin)
            {
                m_IgnitionDelay = m_State.TimeSeconds;
            }
        }
    }

    double CombustionReactor::MoleFraction(GasSpecies species) const
    {
        double total = 0.0;
        for (double amount : m_State.Moles)
        {
            total += amount;
        }
        return total > 0.0 ? m_State.Moles[static_cast<size_t>(species)] / total : 0.0;
    }

    ValidationReport RunCombustionValidation()
    {
        ValidationReport report;
        // 1. 量論比 298 K からの断熱火炎温度（完全燃焼）
        CombustionReactor reactor;
        reactor.Reset(1.0, 298.15, 101325.0);
        SpeciesAmounts products = reactor.Current().Moles;
        const double extent = reactor.MaxProgress();
        for (size_t index = 0; index < GasSpeciesCount; ++index)
        {
            products[index] = std::max(0.0, products[index] + Stoichiometry[index] * extent);
        }
        const double flame = TemperatureFromEnthalpy(products, reactor.Enthalpy(), 2000.0);
        report.push_back({"断熱火炎温度 CH₄–空気 φ=1（完全燃焼）", flame, 2328.0, 25.0, "K",
                          "Turns, An Introduction to Combustion（解離なし）"});

        // 2. 1200 K から反応器を動かし、燃え尽きた後の温度をエンタルピー保存の解と比べる
        reactor.Reset(1.0, 1200.0, 101325.0);
        reactor.Advance(1.0);
        SpeciesAmounts burned{};
        for (size_t index = 0; index < GasSpeciesCount; ++index)
        {
            const double initial = reactor.Current().Moles[index] - Stoichiometry[index] * reactor.Current().Progress;
            burned[index] = std::max(0.0, initial + Stoichiometry[index] * reactor.MaxProgress());
        }
        const double expected = TemperatureFromEnthalpy(burned, reactor.Enthalpy(), 2500.0);
        report.push_back({"反応器の最終温度（1200 K から）", reactor.Current().TemperatureKelvin, expected, 0.5, "K",
                          "エンタルピー保存"});
        report.push_back({"反応の完了率", reactor.Current().Progress / reactor.MaxProgress(), 1.0, 1.0e-6, "",
                          "1 秒で燃え尽きる"});

        // 3. 元素の保存（C, H, O, N の物質量、1 kg あたり）
        const auto elements = [](const SpeciesAmounts& m) {
            const double c = m[0] + m[3];
            const double h = 4.0 * m[0] + 2.0 * m[4];
            const double o = 2.0 * m[1] + 2.0 * m[3] + m[4];
            const double n = 2.0 * m[2];
            return std::array<double, 4>{c, h, o, n};
        };
        CombustionReactor fresh;
        fresh.Reset(1.0, 1200.0, 101325.0);
        const auto before = elements(fresh.Current().Moles);
        const auto after = elements(reactor.Current().Moles);
        double worst = 0.0;
        for (int index = 0; index < 4; ++index)
        {
            worst = std::max(worst, std::fabs(after[index] / before[index] - 1.0));
        }
        report.push_back({"元素の保存（最大の相対誤差）", worst, 0.0, 1.0e-12, "", "化学量論"});
        return report;
    }
}
