#include "growth.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double SafetyFactor = 0.9;
    }

    ColonyGrowth::ColonyGrowth(int width, int height, double cellMeters, double substrate)
        : m_Width(std::max(width, 3)), m_Height(std::max(height, 3)), m_Cell(cellMeters)
    {
        const size_t count = static_cast<size_t>(m_Width) * m_Height;
        m_Substrate.assign(count, substrate);
        m_Biomass.assign(count, 0.0);
        m_NextSubstrate.assign(count, 0.0);
        m_NextBiomass.assign(count, 0.0);
    }

    void ColonyGrowth::Inoculate(int cx, int cy, int radius, double biomass)
    {
        for (int y = std::max(0, cy - radius); y <= std::min(m_Height - 1, cy + radius); ++y)
        {
            for (int x = std::max(0, cx - radius); x <= std::min(m_Width - 1, cx + radius); ++x)
            {
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= radius * radius)
                {
                    m_Biomass[Index(x, y)] = biomass;
                }
            }
        }
    }

    void ColonyGrowth::Step(double dt, const GrowthParameters& p)
    {
        const double scale = 1.0 / (m_Cell * m_Cell);
        // 閉じた境界：外側の隣は自分自身とみなす（流束 0）
        const auto laplacian = [&](const std::vector<double>& field, int x, int y) {
            const double center = field[Index(x, y)];
            const double left = x > 0 ? field[Index(x - 1, y)] : center;
            const double right = x + 1 < m_Width ? field[Index(x + 1, y)] : center;
            const double up = y > 0 ? field[Index(x, y - 1)] : center;
            const double down = y + 1 < m_Height ? field[Index(x, y + 1)] : center;
            return (left + right + up + down - 4.0 * center) * scale;
        };
        for (int y = 0; y < m_Height; ++y)
        {
            for (int x = 0; x < m_Width; ++x)
            {
                const size_t index = Index(x, y);
                const double s = m_Substrate[index];
                const double b = m_Biomass[index];
                // 1 刻みで基質を使い切らないように、増殖量を手持ちの基質で抑える（保存は保たれる）
                const double growth = std::min(p.MaxGrowthRate * s / (p.HalfSaturation + s) * b * dt, s * p.Yield);
                m_NextSubstrate[index] = s + dt * p.SubstrateDiffusivity * laplacian(m_Substrate, x, y) - growth / p.Yield;
                m_NextBiomass[index] = b + dt * p.BiomassDiffusivity * laplacian(m_Biomass, x, y) + growth;
            }
        }
        m_Substrate.swap(m_NextSubstrate);
        m_Biomass.swap(m_NextBiomass);
    }

    void ColonyGrowth::Advance(double seconds, const GrowthParameters& p)
    {
        const double diffusion = std::max({p.SubstrateDiffusivity, p.BiomassDiffusivity, 1.0e-30});
        const double diffusionLimit = SafetyFactor * m_Cell * m_Cell / (4.0 * diffusion);
        // 増殖の陽解法：μ_max dt を 0.05 以下に（指数増殖の 1 刻みの誤差を小さく）
        const double growthLimit = 0.05 / p.MaxGrowthRate;
        const double limit = std::min(diffusionLimit, growthLimit);
        const int steps = std::max(1, static_cast<int>(std::ceil(seconds / limit)));
        for (int step = 0; step < steps; ++step)
        {
            Step(seconds / steps, p);
        }
    }

    double ColonyGrowth::TotalSubstrate() const
    {
        double total = 0.0;
        for (double value : m_Substrate)
        {
            total += value;
        }
        return total;
    }

    double ColonyGrowth::TotalBiomass() const
    {
        double total = 0.0;
        for (double value : m_Biomass)
        {
            total += value;
        }
        return total;
    }

    FieldSlice ColonyGrowth::BiomassSlice() const
    {
        FieldSlice slice;
        slice.Name = "生物量";
        slice.Unit = "kg/m³";
        slice.Width = m_Width;
        slice.Height = m_Height;
        slice.Values.resize(m_Biomass.size());
        std::transform(m_Biomass.begin(), m_Biomass.end(), slice.Values.begin(), [](double v) { return static_cast<float>(v); });
        return slice;
    }

    double ColonyGrowth::BatchResidual(double time, double s, double b, double s0, double b0, const GrowthParameters& p)
    {
        // S + B/Y = 一定 を使った Monod の回分培養の積分形：
        //   μ_max t = (K_s Y / (Y S₀ + B₀) + 1) ln(B / B₀) − K_s Y / (Y S₀ + B₀) ln(S / S₀)
        const double c = p.HalfSaturation * p.Yield / (p.Yield * s0 + b0);
        return (c + 1.0) * std::log(b / b0) - c * std::log(s / s0) - p.MaxGrowthRate * time;
    }

    ValidationReport RunGrowthValidation()
    {
        ValidationReport report;
        const GrowthParameters parameters;

        ColonyGrowth colony(48, 48, 2.0e-4, 1.0);
        colony.Inoculate(24, 24, 3, 0.05);
        const double before = colony.TotalSubstrate() + colony.TotalBiomass() / parameters.Yield;
        colony.Advance(6.0 * 3600.0, parameters);
        const double after = colony.TotalSubstrate() + colony.TotalBiomass() / parameters.Yield;
        report.push_back({"S + B/Y の総量の相対変化（6 時間）", after / before - 1.0, 0.0, 1.0e-12, "", "質量保存"});

        double minimum = 0.0;
        for (int y = 0; y < 48; ++y)
        {
            for (int x = 0; x < 48; ++x)
            {
                minimum = std::min({minimum, colony.Substrate(x, y), colony.Biomass(x, y)});
            }
        }
        report.push_back({"濃度の最小値（非負性）", minimum, 0.0, 1.0e-12, "kg/m³", ""});

        // 一様（拡散が効かない）な回分培養：解析解の残差を μ_max t に対する比で見る
        ColonyGrowth batch(3, 3, 1.0e-3, 1.0);
        batch.Inoculate(1, 1, 3, 0.01);
        const double hours = 5.0;
        batch.Advance(hours * 3600.0, parameters);
        const double residual =
            ColonyGrowth::BatchResidual(hours * 3600.0, batch.Substrate(1, 1), batch.Biomass(1, 1), 1.0, 0.01, parameters);
        report.push_back({"回分培養の解析解との差（μ_max t に対する比）", residual / (parameters.MaxGrowthRate * hours * 3600.0),
                          0.0, 0.02, "", "Monod 式の積分形"});
        return report;
    }
}
