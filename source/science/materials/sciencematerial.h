#pragma once

#include "science/chemistry/corrosion.h"
#include "science/core/validationreport.h"
#include "science/optics/spectral.h"

#include <string_view>

namespace Science
{
    enum class ScienceMaterialKind
    {
        CarbonSteel, // 大気腐食で錆びる
        Silicon,     // 高温の乾燥 O₂ で酸化膜が育ち、膜厚で干渉色が変わる
        Count
    };

    // 描画に渡す見た目（線形 sRGB）。物理量から決まる値と、表示用に仮定した値を分けて持つ。
    struct ScienceMaterialAppearance
    {
        Rgb BaseColor{};          // 垂直入射の分光反射率から求めた色
        double Roughness = 0.5;   // 表示用の仮定（錆の被覆率で補間）
        double Metallic = 1.0;    // 表示用の仮定
        double RustCoverage = 0;  // 0..1（表示用の仮定：1 − exp(−D / 5 µm)）
    };

    // 環境にさらされて状態が変わる材料（Science Material）。
    //  炭素鋼：ISO 9223/9224 の侵食深さ → 錆の被覆率 → 色と粗さ
    //  シリコン：Deal–Grove の酸化膜厚 → Airy の薄膜干渉 → 色
    class ScienceMaterial
    {
    public:
        explicit ScienceMaterial(ScienceMaterialKind kind = ScienceMaterialKind::CarbonSteel);

        static std::string_view Name(ScienceMaterialKind kind);

        void Reset();
        // seconds [s] だけさらす。surfaceKelvin は材料の表面温度（シリコンの酸化に使う）。
        void Expose(const CorrosionEnvironment& atmosphere, double surfaceKelvin, double seconds);

        ScienceMaterialKind Kind() const
        {
            return m_Kind;
        }
        double RustDepthMicrometers() const
        {
            return m_RustDepth;
        }
        double OxideNanometers() const
        {
            return m_OxideMicrometers * 1000.0;
        }
        void SetOxideNanometers(double nanometers);
        ScienceMaterialAppearance Appearance() const;

    private:
        ScienceMaterialKind m_Kind;
        double m_RustDepth = 0.0;        // µm
        double m_OxideMicrometers = 0.0; // µm
    };

    //  1. 酸化膜 0 nm のシリコンの輝度 = 基板の Fresnel 反射率
    //  2. 鉄の垂直入射反射率 = Fresnel の式
    //  3. 1 年さらした鋼の侵食深さ = ISO 9223 の 1 年目の速度
    //  4. 酸化膜で色が変わる（100 nm と 0 nm の色差）
    ValidationReport RunScienceMaterialValidation();
}
