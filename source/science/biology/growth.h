#pragma once

#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"

#include <vector>

namespace Science
{
    // 微生物のコロニーの成長：基質 S を拡散させ、生物量 B は Monod 式で増える（Monod 1949）。
    //   ∂S/∂t = D_S ∇²S − (1/Y) μ(S) B
    //   ∂B/∂t = D_B ∇²B + μ(S) B,  μ(S) = μ_max S / (K_s + S)
    // 2 次元格子、閉じた境界。死滅を入れないので S + B / Y の総量が保存する。
    struct GrowthParameters
    {
        double MaxGrowthRate = 1.0 / 3600.0; // μ_max [1/s]（大腸菌の代表値 ≈ 1 /h）
        double HalfSaturation = 0.1;         // K_s [kg/m³]
        double Yield = 0.5;                  // Y [kg 生物量 / kg 基質]
        double SubstrateDiffusivity = 6.7e-10; // D_S [m²/s]（グルコース、水中 25 °C）
        double BiomassDiffusivity = 1.0e-12;   // D_B [m²/s]（運動による広がりの仮定）
    };

    class ColonyGrowth
    {
    public:
        ColonyGrowth() = default;
        ColonyGrowth(int width, int height, double cellMeters, double substrate);

        void Inoculate(int x, int y, int radius, double biomass);
        void Advance(double seconds, const GrowthParameters& parameters);

        double Substrate(int x, int y) const
        {
            return m_Substrate[Index(x, y)];
        }
        double Biomass(int x, int y) const
        {
            return m_Biomass[Index(x, y)];
        }
        double TotalSubstrate() const;
        double TotalBiomass() const;
        FieldSlice BiomassSlice() const;

        // 拡散なし・一様な系の解析解（陰的）の残差。Monod の回分培養の積分形を使う。
        static double BatchResidual(double time, double substrate, double biomass, double initialSubstrate,
                                    double initialBiomass, const GrowthParameters& parameters);

    private:
        size_t Index(int x, int y) const
        {
            return static_cast<size_t>(y) * m_Width + x;
        }
        void Step(double timeStep, const GrowthParameters& parameters);

        int m_Width = 0;
        int m_Height = 0;
        double m_Cell = 1.0e-3;
        std::vector<double> m_Substrate, m_Biomass, m_NextSubstrate, m_NextBiomass;
    };

    //  1. S + B / Y の総量の保存
    //  2. 一様な回分培養と解析解
    //  3. 濃度の非負性
    ValidationReport RunGrowthValidation();
}
