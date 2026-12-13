#include "reactiondiffusion.h"

#include <algorithm>
#include <cmath>
#include <limits>
#if defined(_M_X64)
#include <emmintrin.h>
#endif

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
        m_StiffnessDirty = true;
    }

    void ReactionDiffusion::SeedCenter(int halfSize)
    {
        std::fill(m_U.begin(), m_U.end(), 1.0);
        std::fill(m_V.begin(), m_V.end(), 0.0);
        m_StiffnessDirty = true;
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
        return 1.0 / (4.0 * diffusion + std::fabs(parameters.FlowX) + std::fabs(parameters.FlowY));
    }

    double ReactionDiffusion::ReactionStiffness(double u, double v)
    {
        // 反応項のヤコビアンの大きさ |∂(uv²)/∂u| + |∂(uv²)/∂v| = v² + 2uv
        const double absoluteU = std::fabs(u);
        const double absoluteV = std::fabs(v);
        return absoluteV * absoluteV + 2.0 * absoluteU * absoluteV;
    }

    double ReactionDiffusion::LargestReactionStiffness() const
    {
        double largest = 0.0;
        for (size_t index = 0; index < m_U.size(); ++index)
        {
            largest = std::max(largest, ReactionStiffness(m_U[index], m_V[index]));
        }
        return largest;
    }

    double ReactionDiffusion::ReactionTimeLimit(const GrayScottParameters& parameters, double largestStiffness)
    {
        // 反応項の大きさに F + k を足した値の逆数。
        // F + k が小さく v が大きくなる条件では、拡散の安定条件より厳しくなる。
        const double stiffness = parameters.Feed + parameters.Kill + largestStiffness;
        if (stiffness > 0.0)
        {
            return 1.0 / stiffness;
        }
        return std::numeric_limits<double>::infinity();
    }

    template <bool Advect>
    double ReactionDiffusion::Step(double timeStep, const GrayScottParameters& p)
    {
        // 次の刻みの安定条件に使う反応項の最大値を、更新と同じ走査で求める（格子をもう一度読まずに済む）。
        double largestStiffness = 0.0;
        const double flowSpeedX = std::fabs(p.FlowX);
        const double flowSpeedY = std::fabs(p.FlowY);
        const int lastX = m_Width - 1;
#if defined(_M_X64)
        // Two independent interior cells per lane pair. Keep the scalar operation order and precision.
        __m128d peak = _mm_setzero_pd();
        const auto dt = _mm_set1_pd(timeStep);
        const auto feed = _mm_set1_pd(p.Feed);
        const auto loss = _mm_set1_pd(p.Feed + p.Kill);
        const auto diffU = _mm_set1_pd(p.DiffusionU);
        const auto diffV = _mm_set1_pd(p.DiffusionV);
#endif
        for (int y = 0; y < m_Height; ++y)
        {
            int up = y - 1;
            if (y == 0)
            {
                up = m_Height - 1;
            }
            int down = y + 1;
            if (down == m_Height)
            {
                down = 0;
            }
            // 行の先頭を指すポインターで読む。周期境界の折り返しは左右の端の 2 列だけで起きる。
            const double* rowU = &m_U[Index(0, y)];
            const double* rowV = &m_V[Index(0, y)];
            const double* upU = &m_U[Index(0, up)];
            const double* upV = &m_V[Index(0, up)];
            const double* downU = &m_U[Index(0, down)];
            const double* downV = &m_V[Index(0, down)];
            const double* upstreamRowU = p.FlowY >= 0.0 ? upU : downU;
            const double* upstreamRowV = p.FlowY >= 0.0 ? upV : downV;
            double* nextU = &m_NextU[Index(0, y)];
            double* nextV = &m_NextV[Index(0, y)];
            const auto updateCell = [&](int x, int left, int right) {
                const double u = rowU[x];
                const double v = rowV[x];
                // 足し合わせの順序は変えない（結果をビット単位で同じに保つ）
                const double laplacianU = rowU[left] + rowU[right] + upU[x] + downU[x] - 4.0 * u;
                const double laplacianV = rowV[left] + rowV[right] + upV[x] + downV[x] - 4.0 * v;
                const double reaction = u * v * v;
                double rateU = p.DiffusionU * laplacianU - reaction + p.Feed * (1.0 - u);
                double rateV = p.DiffusionV * laplacianV + reaction - (p.Feed + p.Kill) * v;
                if constexpr (Advect)
                {
                    const int upstreamX = p.FlowX >= 0.0 ? left : right;
                    rateU += flowSpeedX * (rowU[upstreamX] - u) + flowSpeedY * (upstreamRowU[x] - u);
                    rateV += flowSpeedX * (rowV[upstreamX] - v) + flowSpeedY * (upstreamRowV[x] - v);
                }
                const double newU = u + timeStep * rateU;
                const double newV = v + timeStep * rateV;
                nextU[x] = newU;
                nextV[x] = newV;
                largestStiffness = std::max(largestStiffness, ReactionStiffness(newU, newV));
            };
            // 左端・内側・右端に分け、内側のループから折り返しの分岐をなくす
            updateCell(0, lastX, 1);
            int x = 1;
#if defined(_M_X64)
            for (; x + 1 < lastX; x += 2)
            {
                const auto u = _mm_loadu_pd(rowU + x);
                const auto v = _mm_loadu_pd(rowV + x);
                const auto laplacian = [x](const double* row, const double* above, const double* below, __m128d center) {
                    auto sum = _mm_add_pd(_mm_loadu_pd(row + x - 1), _mm_loadu_pd(row + x + 1));
                    sum = _mm_add_pd(sum, _mm_loadu_pd(above + x));
                    sum = _mm_add_pd(sum, _mm_loadu_pd(below + x));
                    return _mm_sub_pd(sum, _mm_mul_pd(_mm_set1_pd(4.0), center));
                };
                const auto reaction = _mm_mul_pd(_mm_mul_pd(u, v), v);
                auto rateU = _mm_sub_pd(_mm_mul_pd(diffU, laplacian(rowU, upU, downU, u)), reaction);
                rateU = _mm_add_pd(rateU, _mm_mul_pd(feed, _mm_sub_pd(_mm_set1_pd(1.0), u)));
                auto rateV = _mm_add_pd(_mm_mul_pd(diffV, laplacian(rowV, upV, downV, v)), reaction);
                rateV = _mm_sub_pd(rateV, _mm_mul_pd(loss, v));
                if constexpr (Advect)
                {
                    const int upstreamX = p.FlowX >= 0.0 ? x - 1 : x + 1;
                    const auto flow = [&](const double* row, const double* upstream, __m128d center) {
                        const auto dx = _mm_sub_pd(_mm_loadu_pd(row + upstreamX), center);
                        const auto dy = _mm_sub_pd(_mm_loadu_pd(upstream + x), center);
                        return _mm_add_pd(_mm_mul_pd(_mm_set1_pd(flowSpeedX), dx),
                                          _mm_mul_pd(_mm_set1_pd(flowSpeedY), dy));
                    };
                    rateU = _mm_add_pd(rateU, flow(rowU, upstreamRowU, u));
                    rateV = _mm_add_pd(rateV, flow(rowV, upstreamRowV, v));
                }
                const auto newU = _mm_add_pd(u, _mm_mul_pd(dt, rateU));
                const auto newV = _mm_add_pd(v, _mm_mul_pd(dt, rateV));
                _mm_storeu_pd(nextU + x, newU);
                _mm_storeu_pd(nextV + x, newV);
                const auto absU = _mm_andnot_pd(_mm_set1_pd(-0.0), newU);
                const auto absV = _mm_andnot_pd(_mm_set1_pd(-0.0), newV);
                const auto stiffness = _mm_add_pd(_mm_mul_pd(absV, absV),
                    _mm_mul_pd(_mm_mul_pd(_mm_set1_pd(2.0), absU), absV));
                peak = _mm_max_pd(stiffness, peak);
            }
#endif
            for (; x < lastX; ++x)
            {
                updateCell(x, x - 1, x + 1);
            }
            updateCell(lastX, lastX - 1, 0);
        }
#if defined(_M_X64)
        double maxima[2];
        _mm_storeu_pd(maxima, peak);
        largestStiffness = std::max(largestStiffness, std::max(maxima[0], maxima[1]));
#endif
        m_U.swap(m_NextU);
        m_V.swap(m_NextV);
        return largestStiffness;
    }

    void ReactionDiffusion::Advance(double time, const GrayScottParameters& parameters)
    {
        if (m_Width == 0 || !std::isfinite(time) || time <= 0.0 ||
            !std::isfinite(parameters.FlowX) || !std::isfinite(parameters.FlowY))
        {
            return;
        }
        if (m_StiffnessDirty)
        {
            m_LargestStiffness = LargestReactionStiffness();
            m_StiffnessDirty = false;
        }
        const double transportLimit = StableTimeStep(parameters);
        const bool hasFlow = parameters.FlowX != 0.0 || parameters.FlowY != 0.0;
        double remaining = time;
        while (remaining > 0.0)
        {
            const double reactionLimit = ReactionTimeLimit(parameters, m_LargestStiffness);
            double stepLimit = std::min(transportLimit, reactionLimit);
            if (hasFlow)
            {
                // 輸送と反応を同じ陽的更新で足すため、濃度を減らす係数の上限も足す。
                stepLimit = 1.0 / (1.0 / transportLimit + 1.0 / reactionLimit);
            }
            const double timeStep = std::min(remaining, SafetyFactor * stepLimit);
            if (remaining - timeStep == remaining)
            {
                break;
            }
            m_LargestStiffness = hasFlow ? Step<true>(timeStep, parameters) : Step<false>(timeStep, parameters);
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
