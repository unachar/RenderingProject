#pragma once

#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"

#include <vector>

namespace Science
{
    // Gray–Scott の反応拡散（Pearson 1993, Science 261）：U + 2V → 3V、V → P。
    //   ∂u/∂t = D_u ∇²u − u v² + F (1 − u)
    //   ∂v/∂t = D_v ∇²v + u v² − (F + k) v
    // 無次元の 2 次元格子（格子間隔 1）、周期境界、陽的オイラー法。
    // 一様流では U と V に同じ速度を適用し、移流項 −cₓ∂/∂x − cᵧ∂/∂y を風上差分で評価する。
    struct GrayScottParameters
    {
        double DiffusionU = 0.16;
        double DiffusionV = 0.08;
        double Feed = 0.035; // F
        double Kill = 0.060; // k
        double FlowX = 0.0; // 格子セル / 無次元時間。正は右方向。
        double FlowY = 0.0; // 格子セル / 無次元時間。正は行番号が増える方向。
    };

    class ReactionDiffusion
    {
    public:
        ReactionDiffusion() = default;
        ReactionDiffusion(int width, int height);

        // 一様な u = 1, v = 0 に、中央の正方形だけ u ≈ 0.5, v ≈ 0.25 を置く（Pearson と同じ初期条件）
        void SeedCenter(int halfSize);
        // 輸送の安定条件 dt ≤ 1 / (4 max(D) + |cₓ| + |cᵧ|)
        double StableTimeStep(const GrayScottParameters& parameters) const;
        // time だけ進める。刻みは拡散と反応の安定条件の 0.9 倍以下に分ける。
        void Advance(double time, const GrayScottParameters& parameters);

        int Width() const
        {
            return m_Width;
        }
        int Height() const
        {
            return m_Height;
        }
        double U(int x, int y) const
        {
            return m_U[Index(x, y)];
        }
        double V(int x, int y) const
        {
            return m_V[Index(x, y)];
        }
        void Set(int x, int y, double u, double v);
        double TotalU() const;
        double TotalV() const;
        double MinimumValue() const;
        FieldSlice SliceV() const;

    private:
        size_t Index(int x, int y) const
        {
            return static_cast<size_t>(y) * m_Width + x;
        }
        static double ReactionStiffness(double u, double v);
        double LargestReactionStiffness() const;
        // 反応項の陽解法の安定条件。largestStiffness は格子全体の ReactionStiffness の最大値。
        static double ReactionTimeLimit(const GrayScottParameters& parameters, double largestStiffness);
        // 1 刻み進め、進めた後の格子での ReactionStiffness の最大値を返す（次の刻みの安定条件に使う）。
        template <bool Advect>
        double Step(double timeStep, const GrayScottParameters& parameters);

        int m_Width = 0;
        int m_Height = 0;
        std::vector<double> m_U, m_V, m_NextU, m_NextV;
        double m_LargestStiffness = 0.0;
        bool m_StiffnessDirty = false;
    };

    //  1. F = k = 0 のとき u + v の総量が保存する（反応 uv² が打ち消し合い、周期境界の拡散は総量を変えない）
    //  2. 一様な場は拡散で変わらない
    //  3. 濃度が負にならない
    //  4. 一様な定常解 (u, v) = (1, 0) が保たれる
    ValidationReport RunReactionDiffusionValidation();
}
