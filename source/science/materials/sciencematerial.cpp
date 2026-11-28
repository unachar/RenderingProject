#include "sciencematerial.h"

#include <algorithm>
#include <cmath>
#include <complex>

namespace Science
{
    namespace
    {
        constexpr double SecondsPerYear = 365.25 * 86400.0;
        constexpr double SecondsPerHour = 3600.0;
        constexpr double NativeOxideMicrometers = 0.002; // 室温の自然酸化膜 ≈ 2 nm

        // 可視域の代表値として 550 nm 付近の複素屈折率を一定で使う（分散は無視する近似）
        const std::complex<double> IronIndex(2.92, 3.05);    // Johnson & Christy 1974
        const std::complex<double> SiliconIndex(4.08, 0.04); // Green 2008, 550 nm
        constexpr double SilicaIndex = 1.46;                 // 熱酸化 SiO₂（Malitson 1965）

        // 表示用の仮定：錆（主に FeOOH・Fe₂O₃）の色と、被覆率が 1 − 1/e になる侵食深さ
        constexpr Rgb RustColor{0.25, 0.09, 0.04};
        constexpr double RustCoverageDepth = 5.0; // µm
        constexpr double SteelRoughness = 0.3;
        constexpr double RustRoughness = 0.9;

        double NormalReflectance(std::complex<double> index)
        {
            return std::norm((1.0 - index) / (1.0 + index));
        }
    }

    ScienceMaterial::ScienceMaterial(ScienceMaterialKind kind) : m_Kind(kind)
    {
        Reset();
    }

    std::string_view ScienceMaterial::Name(ScienceMaterialKind kind)
    {
        switch (kind)
        {
        case ScienceMaterialKind::CarbonSteel:
            return "炭素鋼";
        case ScienceMaterialKind::Silicon:
            return "シリコン";
        default:
            return "?";
        }
    }

    void ScienceMaterial::Reset()
    {
        m_RustDepth = 0.0;
        m_OxideMicrometers = m_Kind == ScienceMaterialKind::Silicon ? NativeOxideMicrometers : 0.0;
    }

    void ScienceMaterial::SetOxideNanometers(double nanometers)
    {
        m_OxideMicrometers = std::max(nanometers, 0.0) / 1000.0;
    }

    void ScienceMaterial::Expose(const CorrosionEnvironment& atmosphere, double surfaceKelvin, double seconds)
    {
        if (seconds <= 0.0)
        {
            return;
        }
        if (m_Kind == ScienceMaterialKind::CarbonSteel)
        {
            m_RustDepth = AtmosphericCorrosion::AdvanceDepth(m_RustDepth, atmosphere, seconds / SecondsPerYear);
            return;
        }
        // Deal–Grove は 700 °C 以上の熱酸化のモデル。それ未満では成長を止める（室温の自然酸化膜は一定とみなす）。
        if (surfaceKelvin >= 973.15)
        {
            m_OxideMicrometers = ThermalOxidation::Thickness(m_OxideMicrometers, surfaceKelvin, seconds / SecondsPerHour);
        }
    }

    ScienceMaterialAppearance ScienceMaterial::Appearance() const
    {
        ScienceMaterialAppearance appearance;
        if (m_Kind == ScienceMaterialKind::CarbonSteel)
        {
            const double bare = NormalReflectance(IronIndex);
            const double coverage = 1.0 - std::exp(-m_RustDepth / RustCoverageDepth);
            for (int channel = 0; channel < 3; ++channel)
            {
                appearance.BaseColor[channel] = bare + coverage * (RustColor[channel] - bare);
            }
            appearance.RustCoverage = coverage;
            appearance.Roughness = SteelRoughness + coverage * (RustRoughness - SteelRoughness);
            appearance.Metallic = 1.0 - coverage;
            return appearance;
        }
        const double thickness = m_OxideMicrometers * 1000.0;
        appearance.BaseColor = Spectral::ReflectanceColor([&](double wavelength) {
            return Spectral::ThinFilmReflectance(wavelength, 1.0, SilicaIndex, thickness, SiliconIndex);
        });
        for (double& value : appearance.BaseColor)
        {
            value = std::clamp(value, 0.0, 1.0);
        }
        appearance.Roughness = 0.05;
        appearance.Metallic = 0.0; // 色は干渉で決まるので、描画側は誘電体として扱う
        return appearance;
    }

    ValidationReport RunScienceMaterialValidation()
    {
        ValidationReport report;
        ScienceMaterial silicon(ScienceMaterialKind::Silicon);
        silicon.SetOxideNanometers(0.0);
        const Rgb bare = silicon.Appearance().BaseColor;
        const double luminance = 0.2126 * bare[0] + 0.7152 * bare[1] + 0.0722 * bare[2];
        report.push_back({"酸化膜 0 nm のシリコンの輝度", luminance, NormalReflectance(SiliconIndex), 2.0e-3, "",
                          "Fresnel の垂直入射反射率"});

        const ScienceMaterial steel(ScienceMaterialKind::CarbonSteel);
        report.push_back({"錆のない鋼の反射率", steel.Appearance().BaseColor[1],
                          (std::pow(2.92 - 1.0, 2) + 3.05 * 3.05) / (std::pow(2.92 + 1.0, 2) + 3.05 * 3.05), 1.0e-12, "",
                          "R = ((n−1)² + k²) / ((n+1)² + k²)"});

        ScienceMaterial exposed(ScienceMaterialKind::CarbonSteel);
        const CorrosionEnvironment urban;
        for (int day = 0; day < 365; ++day)
        {
            exposed.Expose(urban, 288.15, 86400.0 * 365.25 / 365.0);
        }
        report.push_back({"1 年さらした鋼の侵食深さ", exposed.RustDepthMicrometers(),
                          AtmosphericCorrosion::FirstYearRateMicrometers(urban), 1.0e-9, "µm", "ISO 9223:2012"});

        silicon.SetOxideNanometers(100.0);
        const Rgb coated = silicon.Appearance().BaseColor;
        double difference = 0.0;
        for (int channel = 0; channel < 3; ++channel)
        {
            difference = std::max(difference, std::fabs(coated[channel] - bare[channel]));
        }
        report.push_back({"酸化膜 100 nm による色の変化（あり = 1）", difference > 0.05 ? 1.0 : 0.0, 1.0, 0.0, "",
                          "薄膜干渉"});
        return report;
    }
}
