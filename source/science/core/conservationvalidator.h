#pragma once

#include <cmath>
#include <string_view>

namespace Science
{
    // 閉じた収支 「現在量 = 初期量 + 流入 − 流出」 からのずれを記録する。
    // ずれは数値スキーム（非保存な移流など）による誤差で、物理的な生成・消滅ではない。
    class ConservationValidator
    {
    public:
        ConservationValidator() = default;
        ConservationValidator(std::string_view quantity, std::string_view unit) : m_Quantity(quantity), m_Unit(unit)
        {
        }

        void Reset(double initialAmount)
        {
            m_Initial = initialAmount;
            m_Current = initialAmount;
            m_Inflow = 0.0;
            m_Outflow = 0.0;
        }
        void AddInflow(double amount)
        {
            m_Inflow += amount;
        }
        void AddOutflow(double amount)
        {
            m_Outflow += amount;
        }
        void Measure(double currentAmount)
        {
            m_Current = currentAmount;
        }

        double Expected() const
        {
            return m_Initial + m_Inflow - m_Outflow;
        }
        double Residual() const
        {
            return m_Current - Expected();
        }
        // 初期量に対する相対誤差。初期量が 0 の場合は流入量を基準にする。
        double RelativeResidual() const
        {
            const double scale = std::fmax(std::fabs(m_Initial), std::fabs(m_Inflow));
            return scale > 0.0 ? Residual() / scale : 0.0;
        }
        double Initial() const
        {
            return m_Initial;
        }
        double Current() const
        {
            return m_Current;
        }
        double Inflow() const
        {
            return m_Inflow;
        }
        double Outflow() const
        {
            return m_Outflow;
        }
        std::string_view Quantity() const
        {
            return m_Quantity;
        }
        std::string_view Unit() const
        {
            return m_Unit;
        }

    private:
        std::string_view m_Quantity;
        std::string_view m_Unit;
        double m_Initial = 0.0;
        double m_Current = 0.0;
        double m_Inflow = 0.0;
        double m_Outflow = 0.0;
    };
}
