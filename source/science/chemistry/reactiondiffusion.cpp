#include "reactiondiffusion.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace Science
{
    namespace
    {
        constexpr double SafetyFactor = 0.9;

        int Wrap(int value, int size)
        {
            return (value % size + size) % size;
        }
    }

    ReactionDiffusion::ReactionDiffusion(int width, int height)
        : m_Width(std::max(width, 3)), m_Height(std::max(height, 3))
    {
        const size_t count = static_cast<size_t>(m_Width) * m_Height;
        m_U.assign(count, 1.0);
        m_V.assign(count, 0.0);
        m_NextU.assign(count, 0.0);
        m_NextV.assign(count, 0.0);
    }

    void ReactionDiffusion::Set(int x, int y, double u, double v)
    {
        const size_t index = Index(Wrap(x, m_Width), Wrap(y, m_Height));
        m_U[index] = u;
        m_V[index] = v;
    }

    void ReactionDiffusion::SeedCenter(int halfSize)
    {
        std::fill(m_U.begin(), m_U.end(), 1.0);
        std::fill(m_V.begin(), m_V.end(), 0.0);
        const int cx = m_Width / 2;
        const int cy = m_Height / 2;
        for (int y = cy - halfSize; y < cy + halfSize; ++y)
        {
            for (int x = cx - halfSize; x < cx + halfSize; ++x)
            {
                // 対称性を崩すため、Pearson と同様にわずかな揺らぎを加える（決定的）
                const double noise = 0.01 * std::sin(12.9898 * x + 78.233 * y);
                Set(x, y, 0.5 + noise, 0.25 - noise);
            }
        }
    }

    double ReactionDiffusion::StableTimeStep(const GrayScottParameters& parameters) const
    {
        const double diffusion = std::max({parameters.DiffusionU, parameters.DiffusionV, 1.0e-9});
        return 1.0 / (4.0 * diffusion);
    }

    double ReactionDiffusion::ReactionTimeLimit(const GrayScottParameters& parameters) const
    {
        // 反応項のヤコビアンの大きさ |∂(uv²)/∂u| + |∂(uv²)/∂v| = v² + 2uv に F + k を足した値の逆数。
        // F + k が小さく v が大きくなる条件では、拡散の安定条件より厳しくなる。
        double stiffness = parameters.Feed + parameters.Kill;
        double largest = 0.0;
        for (size_t index = 0; index < m_U.size(); ++index)
        {
            const double u = std::fabs(m_U[index]);
            const double v = std::fabs(m_V[index]);
            largest = std::max(largest, v * v + 2.0 * u * v);
        }
        stiffness += largest;
        return stiffness > 0.0 ? 1.0 / stiffness : std::numeric_limits<double>::infinity();
    }

    void ReactionDiffusion::Step(double timeStep, const GrayScottParameters& p)
    {
        for (int y = 0; y < m_Height; ++y)
        {
            const int up = Wrap(y - 1, m_Height);
            const int down = Wrap(y + 1, m_Height);
            for (int x = 0; x < m_Width; ++x)
            {
                const int left = Wrap(x - 1, m_Width);
                const int right = Wrap(x + 1, m_Width);
                const size_t center = Index(x, y);
                const double u = m_U[center];
                const double v = m_V[center];
                const double laplacianU =
                    m_U[Index(left, y)] + m_U[Index(right, y)] + m_U[Index(x, up)] + m_U[Index(x, down)] - 4.0 * u;
                const double laplacianV =
                    m_V[Index(left, y)] + m_V[Index(right, y)] + m_V[Index(x, up)] + m_V[Index(x, down)] - 4.0 * v;
                const double reaction = u * v * v;
                m_NextU[center] = u + timeStep * (p.DiffusionU * laplacianU - reaction + p.Feed * (1.0 - u));
                m_NextV[center] = v + timeStep * (p.DiffusionV * laplacianV + reaction - (p.Feed + p.Kill) * v);
            }
        }
        m_U.swap(m_NextU);
        m_V.swap(m_NextV);
    }

    void ReactionDiffusion::Advance(double time, const GrayScottParameters& parameters)
    {
        if (m_Width == 0 || time <= 0.0)
        {
            return;
        }
        const double diffusionLimit = SafetyFactor * StableTimeStep(parameters);
        double remaining = time;
        while (remaining > 0.0)
        {
            const double timeStep = std::min({remaining, diffusionLimit, SafetyFactor * ReactionTimeLimit(parameters)});
            Step(timeStep, parameters);
            remaining -= timeStep;
        }
    }

    double ReactionDiffusion::TotalU() const
    {
        double total = 0.0;
        for (double value : m_U)
        {
            total += value;
        }
        return total;
    }

    double ReactionDiffusion::TotalV() const
    {
        double total = 0.0;
        for (double value : m_V)
        {
            total += value;
        }
        return total;
    }

    double ReactionDiffusion::MinimumValue() const
    {
        const double minimumU = *std::min_element(m_U.begin(), m_U.end());
        const double minimumV = *std::min_element(m_V.begin(), m_V.end());
        return std::min(minimumU, minimumV);
    }

    FieldSlice ReactionDiffusion::SliceV() const
    {
        FieldSlice slice;
        slice.Name = "V の濃度";
        slice.Width = m_Width;
        slice.Height = m_Height;
        slice.FixedMinimum = 0.0f;
        slice.FixedMaximum = 0.5f;
        slice.Values.resize(m_V.size());
        std::transform(m_V.begin(), m_V.end(), slice.Values.begin(), [](double v) { return static_cast<float>(v); });
        return slice;
    }

    ValidationReport RunReactionDiffusionValidation()
    {
        ValidationReport report;

        GrayScottParameters closed;
        closed.Feed = 0.0;
        closed.Kill = 0.0;
        ReactionDiffusion seeded(64, 64);
        seeded.SeedCenter(8);
        const double before = seeded.TotalU() + seeded.TotalV();
        seeded.Advance(2000.0, closed);
        const double after = seeded.TotalU() + seeded.TotalV();
        report.push_back({"F = k = 0 での u + v の総量（相対変化）", after / before - 1.0, 0.0, 1.0e-12, "",
                          "反応項の打ち消し合い・周期境界"});

        // v = 0 なら反応 uv² は 0、F = 0 なので u は拡散だけで動く
        ReactionDiffusion uniform(32, 32);
        for (int y = 0; y < 32; ++y)
        {
            for (int x = 0; x < 32; ++x)
            {
                uniform.Set(x, y, 0.7, 0.0);
            }
        }
        uniform.Advance(500.0, closed);
        double spread = 0.0;
        for (int y = 0; y < 32; ++y)
        {
            for (int x = 0; x < 32; ++x)
            {
                spread = std::max(spread, std::fabs(uniform.U(x, y) - 0.7));
            }
        }
        report.push_back({"一様な場の拡散による変化", spread, 0.0, 1.0e-12, "", "∇²(一様) = 0"});

        const GrayScottParameters pattern; // Pearson のパターン領域（F = 0.035, k = 0.060）
        ReactionDiffusion patterned(96, 96);
        patterned.SeedCenter(10);
        patterned.Advance(3000.0, pattern);
        report.push_back({"パターン形成中の最小濃度（非負性）", std::min(patterned.MinimumValue(), 0.0), 0.0, 1.0e-12, "",
                          "陽解法の安定条件内"});
        // パターンが実際に広がったか（初期の種は 20×20 セル）
        int active = 0;
        for (int y = 0; y < 96; ++y)
        {
            for (int x = 0; x < 96; ++x)
            {
                active += patterned.V(x, y) > 0.1 ? 1 : 0;
            }
        }
        report.push_back({"パターンの広がり（v > 0.1 のセルが種より多い）", active > 400 ? 1.0 : 0.0, 1.0, 0.0, "",
                          "Pearson 1993 の自己複製パターン"});

        ReactionDiffusion trivial(16, 16);
        trivial.Advance(1000.0, pattern);
        report.push_back({"一様定常解 (1, 0) の保持（v の総量）", trivial.TotalV(), 0.0, 1.0e-12, "", "u = 1, v = 0 は定常解"});
        return report;
    }
}
