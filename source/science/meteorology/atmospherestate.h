#pragma once

#include <optional>
#include <vector>

namespace Science
{
    // ワールド全体で共有する大気の状態。雲・霧・降水など、大気を使う全ての現象がこれを参照する。
    // 値は表示に合わせた単位（°C, hPa, %, K/km）で保持し、計算時に SI 単位へ換算する。
    struct AtmosphereSettings
    {
        // ---- ワールドとの対応
        float MetersPerWorldUnit = 1.0f;
        float GroundWorldHeight = 0.0f; // 地表（高度 0 m）に対応するワールド Y

        // ---- 地表付近の空気
        float SurfaceTemperatureCelsius = 25.0f;
        float SurfacePressureHectopascals = 1013.25f;
        float SurfaceRelativeHumidityPercent = 70.0f; // 液体の水に対する相対湿度

        // ---- 鉛直構造：混合層（温位・比湿が一定）の上に、一定の気温減率の自由大気を置く。
        // 自由大気の途中に気温の逆転層を置くと、積雲の雲頂がそこで抑えられる（貿易風逆転層など）。
        float BoundaryLayerDepthMeters = 500.0f;
        float FreeLapseRateKelvinPerKilometer = 6.5f;
        float FreeRelativeHumidityPercent = 75.0f;      // 混合層の上端から逆転層まで
        float InversionHeightMeters = 2000.0f;
        float InversionStrengthKelvin = 4.0f;           // 0 で逆転層なし
        float AboveInversionRelativeHumidityPercent = 30.0f;
        float AboveInversionLapseRateKelvinPerKilometer = 4.0f;
        float TropopauseHeightMeters = 11000.0f; // これより上は等温

        // ---- 一般風（雲の領域ごと流れる）
        float WindSpeedMetersPerSecond = 5.0f;
        float WindDirectionDegrees = 0.0f; // 風が吹いていく向き。+X から +Z へ測る
        // 風の鉛直シア：上空ほど一般風と同じ向きに風が強まる分。地表の 0 からシア層の上端まで直線的に増え、その上は一定。
        // 積乱雲の雲頂が風下へ流され、かなとこ雲になる。
        float WindShearMetersPerSecond = 0.0f;
        float ShearLayerTopMeters = 10000.0f;

        // ---- 地表のエネルギー収支
        float SensibleHeatFluxWattsPerSquareMeter = 60.0f;
        float LatentHeatFluxWattsPerSquareMeter = 180.0f;
        float RadiativeCoolingKelvinPerDay = 2.0f;

        // ---- 雲の微物理
        // 雲粒の数濃度。海洋性 ~50–100、大陸性 ~300–1000 cm⁻³（Miles et al. 2000, J. Atmos. Sci. 57, 295）
        float CloudDropletNumberPerCubicCentimeter = 150.0f;

        void Validate();
    };

    struct AtmosphereSample
    {
        double TemperatureKelvin;
        double PressurePascals;
        double DensityKilogramsPerCubicMeter;
        double SpecificHumidity;         // kg/kg
        double PotentialTemperatureKelvin;
        double ExnerFunction;            // Π = (p/p₀)^(R_d/c_pd)
    };

    // 地表の空気塊を持ち上げたときの診断値（高さは地表からの m）。
    struct ParcelAnalysis
    {
        std::optional<double> LiftingCondensationLevel; // 雲底
        std::optional<double> LevelOfFreeConvection;
        std::optional<double> EquilibriumLevel;          // 対流雲の雲頂
        double ConvectiveAvailablePotentialEnergy = 0.0; // J/kg
        double ConvectiveInhibition = 0.0;               // J/kg（負の浮力の積分、0 以下）
    };

    // 設定から静水圧平衡の鉛直プロファイルを作り、高さで補間して返す。
    class AtmosphereProfile
    {
    public:
        static constexpr double LevelSpacingMeters = 10.0;
        static constexpr double TopMeters = 20000.0;

        explicit AtmosphereProfile(const AtmosphereSettings& settings);
        AtmosphereSample At(double heightMeters) const;
        // 混合層の空気塊を擬似断熱的に持ち上げる（凝結物は直ちに取り除く）。
        ParcelAnalysis LiftSurfaceParcel() const;

    private:
        std::vector<AtmosphereSample> m_Levels;
        AtmosphereSettings m_Settings;
    };
}
