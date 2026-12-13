#pragma once

#include "naturalsciencecomponent.h"

namespace Science
{
    // Scene 保存と Inspector で、同じ項目と編集範囲を使う。
    template <typename Group> void VisitNaturalScienceParameters(NaturalScienceComponent& settings, Group&& group)
    {
        auto& time = settings.Simulation.Time;
        auto& air = settings.Simulation.Atmosphere;
        auto& clouds = settings.Simulation.Clouds;
        auto& heat = settings.Simulation.Heat;
        auto& chemistry = settings.Simulation.Chemistry;
        auto& lab = settings.Simulation.Laboratory;
        auto& optics = settings.Optics;
        auto& transport = settings.Transport;

        group("time", "時間", [&](auto field) {
            field("Paused", "一時停止", time.Paused);
            field("TimeScale", "物理時間倍率", time.TimeScale, 0.0f, 600.0f, "%.1f 倍");
            field("BudgetMillisecondsPerSecond", "計算予算（0 で無制限）", time.BudgetMillisecondsPerSecond, 0.0f, 1000.0f, "%.0f ms/s");
        });
        group("atmosphere", "大気", [&](auto field) {
            field("MetersPerWorldUnit", "ワールド単位の長さ", air.MetersPerWorldUnit, 0.01f, 1000.0f, "%.2f m");
            field("GroundWorldHeight", "地表のワールド高さ", air.GroundWorldHeight, -100000.0f, 100000.0f, "%.1f");
            field("SurfaceTemperatureCelsius", "地表気温", air.SurfaceTemperatureCelsius, -30.0f, 45.0f, "%.1f °C");
            field("SurfacePressureHectopascals", "地表気圧", air.SurfacePressureHectopascals, 500.0f, 1100.0f, "%.1f hPa");
            field("SurfaceRelativeHumidityPercent", "地表の相対湿度", air.SurfaceRelativeHumidityPercent, 1.0f, 100.0f, "%.1f %%");
            field("BoundaryLayerDepthMeters", "混合層の厚さ", air.BoundaryLayerDepthMeters, 0.0f, 4000.0f, "%.0f m");
            field("FreeLapseRateKelvinPerKilometer", "自由大気の気温減率", air.FreeLapseRateKelvinPerKilometer, 0.0f, 9.8f, "%.1f K/km");
            field("FreeRelativeHumidityPercent", "自由大気の相対湿度", air.FreeRelativeHumidityPercent, 1.0f, 100.0f, "%.1f %%");
            field("InversionHeightMeters", "逆転層の高さ", air.InversionHeightMeters, 0.0f, 15000.0f, "%.0f m");
            field("InversionStrengthKelvin", "逆転層の強さ", air.InversionStrengthKelvin, 0.0f, 20.0f, "%.1f K");
            field("AboveInversionLapseRateKelvinPerKilometer", "逆転層より上の気温減率", air.AboveInversionLapseRateKelvinPerKilometer, 0.0f, 9.8f, "%.1f K/km");
            field("AboveInversionRelativeHumidityPercent", "逆転層より上の相対湿度", air.AboveInversionRelativeHumidityPercent, 1.0f, 100.0f, "%.1f %%");
            field("TropopauseHeightMeters", "対流圏界面の高さ", air.TropopauseHeightMeters, 2000.0f, 18000.0f, "%.0f m");
            field("WindSpeedMetersPerSecond", "風速", air.WindSpeedMetersPerSecond, 0.0f, 60.0f, "%.1f m/s");
            field("WindDirectionDegrees", "風が吹く向き", air.WindDirectionDegrees, -180.0f, 180.0f, "%.0f°");
            field("WindShearMetersPerSecond", "風の鉛直シア", air.WindShearMetersPerSecond, 0.0f, 40.0f, "%.1f m/s");
            field("ShearLayerTopMeters", "シア層の上端", air.ShearLayerTopMeters, 500.0f, 18000.0f, "%.0f m");
            field("SensibleHeatFluxWattsPerSquareMeter", "顕熱フラックス", air.SensibleHeatFluxWattsPerSquareMeter, -100.0f, 800.0f, "%.0f W/m²");
            field("LatentHeatFluxWattsPerSquareMeter", "潜熱フラックス", air.LatentHeatFluxWattsPerSquareMeter, -100.0f, 1000.0f, "%.0f W/m²");
            field("RadiativeCoolingKelvinPerDay", "放射冷却", air.RadiativeCoolingKelvinPerDay, 0.0f, 20.0f, "%.1f K/日");
            field("CloudDropletNumberPerCubicCentimeter", "雲粒の数濃度", air.CloudDropletNumberPerCubicCentimeter, 10.0f, 3000.0f, "%.0f cm⁻³");
        });
        group("clouds", "雲・降水", [&](auto field) {
            field("Enabled", "物理雲をシーンで実行", clouds.Enabled);
            field("DomainWidthMeters", "計算領域の幅", clouds.DomainWidthMeters, 640.0f, 25600.0f, "%.0f m");
            field("HorizontalCells", "水平セル数", clouds.HorizontalCells, 32, 128, "%d");
            field("SurfaceHeterogeneity", "地表の不均一さ", clouds.SurfaceHeterogeneity, 0.0f, 1.0f, "%.2f");
            field("SpinUpMinutes", "スピンアップ", clouds.SpinUpMinutes, 0.0f, 120.0f, "%.0f 分");
            field("Seed", "乱数シード", clouds.Seed);
            field("ClosedWaterCycle", "閉じた水循環", clouds.ClosedWaterCycle);
            field("InitialSoilWaterMillimeters", "初期の土壌水分", clouds.InitialSoilWaterMillimeters, 0.0f, 500.0f, "%.0f mm");
            field("FieldCapacityMillimeters", "圃場容水量", clouds.FieldCapacityMillimeters, 10.0f, 500.0f, "%.0f mm");
        });
        group("heat", "熱・相変化", [&](auto field) {
            field("Enabled", "熱伝導・相変化を実行", heat.Enabled);
            field("CellsPerSide", "1 辺のセル数", heat.CellsPerSide, 8, 48, "%d");
            field("CellMeters", "セル幅", heat.CellMeters, 0.001f, 1.0f, "%.3f m");
            field("SlabMaterial", "板の物質", heat.SlabMaterial);
            field("BlockMaterial", "塊の物質", heat.BlockMaterial);
            field("BlockCelsius", "塊の初期温度", heat.BlockCelsius, -150.0f, 1000.0f, "%.1f °C");
            field("HeaterWatts", "ヒーター", heat.HeaterWatts, 0.0f, 100000.0f, "%.0f W");
            field("ConvectionCoefficient", "対流熱伝達率", heat.ConvectionCoefficient, 0.0f, 1000.0f, "%.1f W/(m²·K)");
            field("SolarIrradiance", "日射", heat.SolarIrradiance, 0.0f, 1400.0f, "%.0f W/m²");
            field("Radiation", "熱放射", heat.Radiation);
            field("Evaporation", "蒸発・結露", heat.Evaporation);
            field("TimeScale", "追加の時間倍率", heat.TimeScale, 0.0f, 1000.0f, "%.1f 倍");
        });
        group("transport", "移流・拡散", [&](auto field) {
            field("CellsX", "X 方向のセル数", transport.CellsX, 8, 96, "%d");
            field("CellsY", "Y 方向のセル数", transport.CellsY, 8, 64, "%d");
            field("CellsZ", "Z 方向のセル数", transport.CellsZ, 8, 96, "%d");
            field("CellMeters", "セル幅", transport.CellMeters, 10.0f, 1000.0f, "%.1f m");
            field("TimeStepSeconds", "希望する刻み（拡散の安定条件で制限）", transport.TimeStepSeconds, 0.1f, 60.0f, "%.2f s");
            field("Diffusivity", "拡散係数", transport.Diffusivity, 0.0f, 1000.0f, "%.1f m²/s");
            field("Steps", "ステップ数", transport.Steps, 0, 100, "%d");
            field("AngularSpeed", "流れの角速度", transport.AngularSpeed, -0.02f, 0.02f, "%+.4f rad/s");
            field("VerticalSpeed", "上昇流の速度", transport.VerticalSpeed, -10.0f, 10.0f, "%+.2f m/s");
            field("RadiusCells", "初期分布の標準偏差", transport.RadiusCells, 1.0f, 24.0f, "%.1f セル");
        });
        group("reactionDiffusion", "反応拡散", [&](auto field) {
            field("ReactionDiffusionEnabled", "反応拡散を実行", chemistry.ReactionDiffusionEnabled);
            field("PatternCells", "格子のセル数", chemistry.PatternCells, 64, 256, "%d");
            field("Feed", "供給率 F", chemistry.Feed, 0.0f, 0.1f, "%.4f");
            field("Kill", "除去率 k", chemistry.Kill, 0.0f, 0.1f, "%.4f");
            field("PatternDiffusionU", "U の拡散係数", chemistry.PatternDiffusionU, 0.0f, 1.0f, "%.4f");
            field("PatternDiffusionV", "V の拡散係数", chemistry.PatternDiffusionV, 0.0f, 1.0f, "%.4f");
            field("PatternSeedHalfSize", "初期領域の半幅（0 で自動）", chemistry.PatternSeedHalfSize, 0, chemistry.PatternCells / 2 - 1, "%d セル");
            field("PatternFlowX", "X 方向の流速", chemistry.PatternFlowX, -1.0f, 1.0f, "%.3f セル/無次元時間");
            field("PatternFlowY", "Y 方向の流速", chemistry.PatternFlowY, -1.0f, 1.0f, "%.3f セル/無次元時間");
            field("PatternTimePerSecond", "実秒あたりの無次元時間", chemistry.PatternTimePerSecond, 0.0f, 2000.0f, "%.1f");
        });
        group("combustion", "燃焼", [&](auto field) {
            field("CombustionEnabled", "燃焼を実行", chemistry.CombustionEnabled);
            field("EquivalenceRatio", "当量比 φ", chemistry.EquivalenceRatio, 0.3f, 3.0f, "%.2f");
            field("InitialKelvin", "初期温度", chemistry.InitialKelvin, 300.0f, 2000.0f, "%.0f K");
            field("CombustionPressureHectopascals", "反応器の気圧", chemistry.CombustionPressureHectopascals, 100.0f, 5000.0f, "%.2f hPa");
            field("CombustionTimeScale", "燃焼の時間倍率", chemistry.CombustionTimeScale, 1.0e-6f, 1.0f, "%.2e 倍");
        });
        group("corrosion", "腐食・酸化", [&](auto field) {
            field("CorrosionEnabled", "腐食・酸化を実行", chemistry.CorrosionEnabled);
            field("SulfurDioxideDeposition", "SO₂ の沈着量", chemistry.SulfurDioxideDeposition, 0.0f, 200.0f, "%.1f mg/(m²·日)");
            field("ChlorideDeposition", "塩化物の沈着量", chemistry.ChlorideDeposition, 0.0f, 1500.0f, "%.1f mg/(m²·日)");
            field("CorrosionDaysPerSecond", "実秒あたりの腐食時間", chemistry.CorrosionDaysPerSecond, 0.0f, 3650.0f, "%.1f 日");
            field("FurnaceCelsius", "シリコンの炉温", chemistry.FurnaceCelsius, 20.0f, 1200.0f, "%.0f °C");
            field("OxidationMinutesPerSecond", "実秒あたりの炉の時間", chemistry.OxidationMinutesPerSecond, 0.0f, 600.0f, "%.1f 分");
        });
        group("spectrum", "分光・干渉", [&](auto field) {
            field("BlackbodyKelvin", "黒体の温度", optics.BlackbodyKelvin, 1000.0f, 20000.0f, "%.0f K");
            field("DispersionIncidenceDegrees", "BK7 への入射角（法線から）", optics.DispersionIncidenceDegrees, 0.0f, 89.0f, "%.1f°");
            field("OxideNanometers", "シリコン酸化膜の厚さ", optics.OxideNanometers, 0.0f, 1500.0f, "%.0f nm");
            field("FilmStartNanometers", "薄膜の厚さ（上端）", optics.FilmStartNanometers, 0.0f, 1500.0f, "%.0f nm");
            field("FilmEndNanometers", "薄膜の厚さ（下端）", optics.FilmEndNanometers, 0.0f, 1500.0f, "%.0f nm");
            field("FilmAmbientIndex", "周囲の屈折率", optics.FilmAmbientIndex, 1.0f, 3.0f, "%.3f");
            field("FilmIndex", "薄膜の屈折率", optics.FilmIndex, 1.0f, 3.0f, "%.3f");
            field("FilmSubstrateIndex", "基板の屈折率", optics.FilmSubstrateIndex, 1.0f, 6.0f, "%.3f");
            field("FilmSubstrateExtinction", "基板の消衰係数", optics.FilmSubstrateExtinction, 0.0f, 8.0f, "%.3f");
            field("FilmIncidenceDegrees", "入射角（法線から）", optics.FilmIncidenceDegrees, 0.0f, 89.0f, "%.1f°");
            field("FilmPolarization", "偏光（0: 無偏光、1: s、2: p）", optics.FilmPolarization, 0, 2, "%d");
            field("FilmDisplayGain", "薄膜の表示輝度倍率", optics.FilmDisplayGain, 0.0f, 10.0f, "%.2f 倍");
        });
        group("geometricOptics", "集光・蜃気楼", [&](auto field) {
            field("CausticMeshReceiver", "実メッシュに集光（caustics.png を使う静的メッシュ1個）", optics.CausticMeshReceiver);
            field("CausticAmplitudeMillimeters", "水面の波の振幅", optics.CausticAmplitudeMillimeters, 0.0f, 20.0f, "%.2f mm");
            field("CausticDepthMeters", "水深", optics.CausticDepthMeters, 0.05f, 3.0f, "%.2f m");
            field("CausticCellMeters", "水面のセル幅", optics.CausticCellMeters, 0.005f, 0.2f, "%.3f m");
            field("CausticWaterIndex", "水の屈折率", optics.CausticWaterIndex, 1.0f, 2.0f, "%.3f");
            field("CausticCells", "水面の 1 辺のセル数", optics.CausticCells, 16, 128, "%d");
            field("CausticPhotons", "セルの 1 辺あたりの光子数", optics.CausticPhotons, 1, 8, "%d");
            field("CausticWaveSpeed", "波の進行速度倍率", optics.CausticWaveSpeed, 0.0f, 10.0f, "%.2f 倍");
            field("MirageExcessKelvin", "地面と空気の温度差", optics.MirageExcessKelvin, -15.0f, 30.0f, "%+.1f K");
            field("MirageScaleMeters", "温度差の厚さ", optics.MirageScaleMeters, 0.05f, 20.0f, "%.2f m");
            field("MirageEyeMeters", "目の高さ", optics.MirageEyeMeters, 0.2f, 10.0f, "%.2f m");
            field("MirageDistanceMeters", "光線を追跡する距離", optics.MirageDistanceMeters, 100.0f, 3000.0f, "%.0f m");
            field("MirageLinearGradient", "追加の屈折率勾配", optics.MirageLinearGradient, -1.0e-5f, 1.0e-5f, "%+.2e 1/m");
        });
        group("erosion", "地形侵食", [&](auto field) {
            field("ErosionEnabled", "侵食を実行", lab.ErosionEnabled);
            field("ErosionCells", "格子のセル数", lab.ErosionCells, 64, 256, "%d");
            field("ErosionCellMeters", "格子のセル幅", lab.ErosionCellMeters, 0.1f, 20.0f, "%.2f m");
            field("ErosionStepsPerSecond", "実秒あたりのステップ数", lab.ErosionStepsPerSecond, 0.0f, 200.0f, "%.1f");
            field("TalusAngleDegrees", "安息角", lab.TalusAngleDegrees, 5.0f, 80.0f, "%.1f°");
            field("RainMillimetersPerStep", "1 ステップの雨量", lab.RainMillimetersPerStep, 0.0f, 50.0f, "%.2f mm");
            field("SedimentCapacity", "土砂の運搬能力", lab.SedimentCapacity, 0.0f, 1.0f, "%.4f");
            field("ThermalErosionRate", "斜面の崩落率", lab.ThermalErosionRate, 0.0f, 0.5f, "%.3f");
            field("ErosionEvaporationFraction", "水の蒸発率", lab.ErosionEvaporationFraction, 0.0f, 1.0f, "%.3f");
            field("ErosionFraction", "流水による侵食率", lab.ErosionFraction, 0.0f, 1.0f, "%.3f");
            field("DepositionFraction", "土砂の堆積率", lab.DepositionFraction, 0.0f, 1.0f, "%.3f");
        });
        group("fields", "電磁場・プラズマ", [&](auto field) {
            field("ElectromagneticEnabled", "電磁場を実行", lab.ElectromagneticEnabled);
            field("FieldStepsPerSecond", "実秒あたりの電磁場ステップ数", lab.FieldStepsPerSecond, 0, 6000, "%d");
            field("SourceFrequencyGigahertz", "波源の周波数", lab.SourceFrequencyGigahertz, 1.0f, 60.0f, "%.2f GHz");
            field("FieldCellMillimeters", "電磁場のセル幅", lab.FieldCellMillimeters, 0.1f, 3.0f, "%.3f mm");
            field("PlasmaEnabled", "プラズマを実行", lab.PlasmaEnabled);
            field("PlasmaTimePerSecond", "実秒あたりの ωₚt", lab.PlasmaTimePerSecond, 0.0f, 100.0f, "%.2f");
            field("PlasmaPerturbation", "初期の変位", lab.PlasmaPerturbation, 0.0f, 0.2f, "%.4f");
            field("PlasmaCells", "プラズマのセル数", lab.PlasmaCells, 16, 256, "%d");
            field("PlasmaParticles", "シミュレーション粒子数", lab.PlasmaParticles, 1024, 100000, "%d");
            field("PlasmaMode", "初期変位の波数モード", lab.PlasmaMode, 1, lab.PlasmaCells / 2, "%d");
        });
        group("astroBio", "天体・生物", [&](auto field) {
            field("GravityEnabled", "天体を実行", lab.GravityEnabled);
            field("GravityDaysPerSecond", "実秒あたりの天体時間", lab.GravityDaysPerSecond, 0.0f, 3650.0f, "%.1f 日");
            field("GravityMaxStepHours", "天体計算の最大刻み", lab.GravityMaxStepHours, 0.25f, 24.0f, "%.2f 時間");
            field("GrowthEnabled", "コロニーの成長を実行", lab.GrowthEnabled);
            field("GrowthHoursPerSecond", "実秒あたりの成長時間", lab.GrowthHoursPerSecond, 0.0f, 24.0f, "%.2f 時間");
            field("MaxGrowthRate", "最大の比増殖速度", lab.Growth.MaxGrowthRate, 0.0, 1.0e-3, "%.3e 1/s");
            field("HalfSaturation", "半飽和定数", lab.Growth.HalfSaturation, 0.001, 10.0, "%.3f kg/m³");
            field("Yield", "収率", lab.Growth.Yield, 0.01, 1.0, "%.3f kg/kg");
            field("SubstrateDiffusivity", "基質の拡散係数", lab.Growth.SubstrateDiffusivity, 0.0, 2.0e-9, "%.3e m²/s");
            field("BiomassDiffusivity", "生物量の拡散係数", lab.Growth.BiomassDiffusivity, 0.0, 2.0e-9, "%.3e m²/s");
        });
    }
}
