#include "cloudprofiles.h"

#include <array>
#include <cstdint>

namespace Science
{
    namespace
    {
        constexpr int16_t MissingObservation = -32768;
        constexpr int MonthsPerYear = 12;
        constexpr std::array<int16_t, 5> TokyoObservations[] = {
#include "jmatokyomonthly.inc"
        };
        static_assert(std::size(TokyoObservations) == (JmaTokyoLastYear - JmaTokyoFirstYear + 1) * MonthsPerYear);

        // ---- 各プロファイル。値は典型的な観測（ゾンデ・地表フラックス）の範囲から選んだ代表値。

        // 晴れた日の午後の小さな積雲。逆転層（2 km）が雲頂を抑え、背の低い綿のような雲が散らばる。
        CloudProfile FairWeatherCumulus()
        {
            CloudProfile profile;
            profile.Name = "晴天積雲（わた雲）";
            profile.Description = "晴れた日の午後に散らばる背の低い積雲。高さ 2 km の逆転層が雲頂を抑えます。\n"
                                  "格子 100 m、64 セル。最も軽い設定です。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 25.0f;
            a.SurfaceRelativeHumidityPercent = 70.0f;
            a.BoundaryLayerDepthMeters = 600.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.5f;
            a.FreeRelativeHumidityPercent = 70.0f;
            a.InversionHeightMeters = 2000.0f;
            a.InversionStrengthKelvin = 4.0f;
            a.AboveInversionRelativeHumidityPercent = 30.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 4.0f;
            a.TropopauseHeightMeters = 11000.0f;
            a.WindSpeedMetersPerSecond = 5.0f;
            a.WindShearMetersPerSecond = 3.0f;
            a.ShearLayerTopMeters = 3000.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = 100.0f;
            a.LatentHeatFluxWattsPerSquareMeter = 200.0f;
            a.RadiativeCoolingKelvinPerDay = 2.0f;
            a.CloudDropletNumberPerCubicCentimeter = 300.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 6400.0f;
            m.HorizontalCells = 64;
            m.SurfaceHeterogeneity = 0.5f;
            m.SpinUpMinutes = 20.0f;
            return profile;
        }

        // 夏の入道雲（雄大積雲）。強い日射と湿った下層で、逆転層（6.5 km）まで塔のように伸びる。
        CloudProfile CumulusCongestus()
        {
            CloudProfile profile;
            profile.Name = "入道雲（雄大積雲）";
            profile.Description = "真夏の強い日射で育つ、塔のようにもくもく盛り上がる積雲。\n"
                                  "雲頂は高さ 6.5 km の逆転層付近で止まります（強い塔は少し突き抜けます）。\n"
                                  "格子 133 m、96 セル（64 セルの約 3.5 倍の計算量）。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 31.0f;
            a.SurfaceRelativeHumidityPercent = 65.0f;
            a.BoundaryLayerDepthMeters = 900.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.5f;
            a.FreeRelativeHumidityPercent = 70.0f;
            a.InversionHeightMeters = 6500.0f;
            a.InversionStrengthKelvin = 6.0f;
            a.AboveInversionRelativeHumidityPercent = 25.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 3.0f;
            a.TropopauseHeightMeters = 12000.0f;
            a.WindSpeedMetersPerSecond = 3.0f;
            a.WindShearMetersPerSecond = 5.0f;
            a.ShearLayerTopMeters = 8000.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = 250.0f;
            a.LatentHeatFluxWattsPerSquareMeter = 350.0f;
            a.RadiativeCoolingKelvinPerDay = 1.5f;
            a.CloudDropletNumberPerCubicCentimeter = 400.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 12800.0f;
            m.HorizontalCells = 96;
            m.SurfaceHeterogeneity = 0.9f;
            m.SpinUpMinutes = 30.0f;
            return profile;
        }

        // 積乱雲。逆転層がなく対流圏界面（11 km）まで達し、上空の強い風で雲頂が風下へ広がってかなとこ雲になる。
        CloudProfile Cumulonimbus()
        {
            CloudProfile profile;
            profile.Name = "積乱雲（かなとこ雲）";
            profile.Description = "逆転層がなく、上昇流が対流圏界面（11 km）まで突き抜ける雷雲。\n"
                                  "上空ほど強い風（シア 20 m/s）で雲頂が風下へ流れ、かなとこ雲になります。\n"
                                  "格子 200 m、96 セル。重いので時間倍率を下げてください。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 31.0f;
            a.SurfaceRelativeHumidityPercent = 65.0f;
            a.BoundaryLayerDepthMeters = 1000.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.5f;
            a.FreeRelativeHumidityPercent = 70.0f;
            a.InversionHeightMeters = 15000.0f;
            a.InversionStrengthKelvin = 0.0f;
            a.AboveInversionRelativeHumidityPercent = 30.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 4.0f;
            a.TropopauseHeightMeters = 11000.0f;
            a.WindSpeedMetersPerSecond = 5.0f;
            a.WindShearMetersPerSecond = 20.0f;
            a.ShearLayerTopMeters = 11000.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = 300.0f;
            a.LatentHeatFluxWattsPerSquareMeter = 400.0f;
            a.RadiativeCoolingKelvinPerDay = 1.5f;
            a.CloudDropletNumberPerCubicCentimeter = 500.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 19200.0f;
            m.HorizontalCells = 96;
            m.SurfaceHeterogeneity = 1.0f;
            m.SpinUpMinutes = 30.0f;
            return profile;
        }

        // 海上の驟雨。雲粒が少なく大きいので雨になりやすく、雲の下に雨柱が垂れる。雲頂は逆転層（5 km）で止まる。
        CloudProfile MaritimeShower()
        {
            CloudProfile profile;
            profile.Name = "驟雨（雨柱のある海洋性積雲）";
            profile.Description = "湿った海上の積雲。雲粒が少なく大きい（60 個/cm³）ため雨が早くでき、\n"
                                  "雲の下に灰色の雨柱が垂れます。格子 200 m、64 セル。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 28.0f;
            a.SurfaceRelativeHumidityPercent = 80.0f;
            a.BoundaryLayerDepthMeters = 500.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.2f;
            a.FreeRelativeHumidityPercent = 80.0f;
            a.InversionHeightMeters = 5000.0f;
            a.InversionStrengthKelvin = 5.0f;
            a.AboveInversionRelativeHumidityPercent = 30.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 3.0f;
            a.TropopauseHeightMeters = 13000.0f;
            a.WindSpeedMetersPerSecond = 6.0f;
            a.WindShearMetersPerSecond = 6.0f;
            a.ShearLayerTopMeters = 6000.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = 60.0f;
            a.LatentHeatFluxWattsPerSquareMeter = 350.0f;
            a.RadiativeCoolingKelvinPerDay = 2.0f;
            a.CloudDropletNumberPerCubicCentimeter = 60.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 12800.0f;
            m.HorizontalCells = 64;
            m.SurfaceHeterogeneity = 0.8f;
            m.SpinUpMinutes = 30.0f;
            return profile;
        }

        // 層積雲。強い逆転層（1 km）の直下に、湿った混合層の上部が一面の雲になる。
        CloudProfile Stratocumulus()
        {
            CloudProfile profile;
            profile.Name = "層積雲（うね雲）";
            profile.Description = "強い逆転層（高さ 1 km、8 K）の下に広がる、低く平たい雲の層。\n"
                                  "曇りの日や海上に多い雲です。格子 100 m、64 セル。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 16.0f;
            a.SurfaceRelativeHumidityPercent = 80.0f;
            a.BoundaryLayerDepthMeters = 900.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.5f;
            a.FreeRelativeHumidityPercent = 90.0f;
            a.InversionHeightMeters = 1000.0f;
            a.InversionStrengthKelvin = 8.0f;
            a.AboveInversionRelativeHumidityPercent = 20.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 5.0f;
            a.TropopauseHeightMeters = 11000.0f;
            a.WindSpeedMetersPerSecond = 7.0f;
            a.WindShearMetersPerSecond = 2.0f;
            a.ShearLayerTopMeters = 1500.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = 15.0f;
            a.LatentHeatFluxWattsPerSquareMeter = 60.0f;
            a.RadiativeCoolingKelvinPerDay = 4.0f;
            a.CloudDropletNumberPerCubicCentimeter = 150.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 6400.0f;
            m.HorizontalCells = 64;
            m.SurfaceHeterogeneity = 0.2f;
            m.SpinUpMinutes = 20.0f;
            return profile;
        }

        // 放射霧。風の弱い夜に地表が冷え、ほぼ飽和した下層が地面から霧になる。
        CloudProfile RadiationFog()
        {
            CloudProfile profile;
            profile.Name = "放射霧・層雲";
            profile.Description = "風の弱い夜明け前、冷えた地表で飽和した空気が地面から霧になります。\n"
                                  "高さ 300 m の逆転層の下に閉じ込められます。格子 50 m、64 セル。";
            AtmosphereSettings& a = profile.Atmosphere;
            a.SurfaceTemperatureCelsius = 8.0f;
            a.SurfaceRelativeHumidityPercent = 97.0f;
            a.BoundaryLayerDepthMeters = 150.0f;
            a.FreeLapseRateKelvinPerKilometer = 6.5f;
            a.FreeRelativeHumidityPercent = 90.0f;
            a.InversionHeightMeters = 300.0f;
            a.InversionStrengthKelvin = 6.0f;
            a.AboveInversionRelativeHumidityPercent = 40.0f;
            a.AboveInversionLapseRateKelvinPerKilometer = 5.0f;
            a.TropopauseHeightMeters = 11000.0f;
            a.WindSpeedMetersPerSecond = 1.5f;
            a.WindShearMetersPerSecond = 0.0f;
            a.ShearLayerTopMeters = 1000.0f;
            a.SensibleHeatFluxWattsPerSquareMeter = -40.0f; // 地表が空気を冷やす
            a.LatentHeatFluxWattsPerSquareMeter = 5.0f;
            a.RadiativeCoolingKelvinPerDay = 8.0f;
            a.CloudDropletNumberPerCubicCentimeter = 200.0f;
            CloudModelSettings& m = profile.Model;
            m.DomainWidthMeters = 3200.0f;
            m.HorizontalCells = 64;
            m.SurfaceHeterogeneity = 0.3f;
            m.SpinUpMinutes = 30.0f;
            return profile;
        }

        bool SameModel(const CloudModelSettings& a, const CloudModelSettings& b)
        {
            return a.DomainWidthMeters == b.DomainWidthMeters && a.HorizontalCells == b.HorizontalCells &&
                   a.SurfaceHeterogeneity == b.SurfaceHeterogeneity && a.SpinUpMinutes == b.SpinUpMinutes &&
                   a.ClosedWaterCycle == b.ClosedWaterCycle &&
                   a.InitialSoilWaterMillimeters == b.InitialSoilWaterMillimeters &&
                   a.FieldCapacityMillimeters == b.FieldCapacityMillimeters;
        }

        bool SameAtmosphere(const AtmosphereSettings& a, const AtmosphereSettings& b)
        {
            return a.SurfaceTemperatureCelsius == b.SurfaceTemperatureCelsius &&
                   a.SurfacePressureHectopascals == b.SurfacePressureHectopascals &&
                   a.SurfaceRelativeHumidityPercent == b.SurfaceRelativeHumidityPercent &&
                   a.BoundaryLayerDepthMeters == b.BoundaryLayerDepthMeters &&
                   a.FreeLapseRateKelvinPerKilometer == b.FreeLapseRateKelvinPerKilometer &&
                   a.FreeRelativeHumidityPercent == b.FreeRelativeHumidityPercent &&
                   a.InversionHeightMeters == b.InversionHeightMeters &&
                   a.InversionStrengthKelvin == b.InversionStrengthKelvin &&
                   a.AboveInversionRelativeHumidityPercent == b.AboveInversionRelativeHumidityPercent &&
                   a.AboveInversionLapseRateKelvinPerKilometer == b.AboveInversionLapseRateKelvinPerKilometer &&
                   a.TropopauseHeightMeters == b.TropopauseHeightMeters &&
                   a.WindSpeedMetersPerSecond == b.WindSpeedMetersPerSecond &&
                   a.WindShearMetersPerSecond == b.WindShearMetersPerSecond &&
                   a.ShearLayerTopMeters == b.ShearLayerTopMeters &&
                   a.SensibleHeatFluxWattsPerSquareMeter == b.SensibleHeatFluxWattsPerSquareMeter &&
                   a.LatentHeatFluxWattsPerSquareMeter == b.LatentHeatFluxWattsPerSquareMeter &&
                   a.RadiativeCoolingKelvinPerDay == b.RadiativeCoolingKelvinPerDay &&
                   a.CloudDropletNumberPerCubicCentimeter == b.CloudDropletNumberPerCubicCentimeter;
        }
    }

    const std::vector<CloudProfile>& CloudProfiles()
    {
        static const std::vector<CloudProfile> profiles = [] {
            std::vector<CloudProfile> list{FairWeatherCumulus(), CumulusCongestus(), Cumulonimbus(),
                                           MaritimeShower(),     Stratocumulus(),    RadiationFog()};
            for (CloudProfile& profile : list)
            {
                profile.Atmosphere.Validate();
                profile.Model.Validate();
            }
            return list;
        }();
        return profiles;
    }

    void ApplyCloudProfile(const CloudProfile& profile, AtmosphereSettings& atmosphere, CloudModelSettings& model)
    {
        // ワールドとの対応と風向き（シーンの配置に合わせた値）は、プロファイルで変えない。
        const float metersPerWorldUnit = atmosphere.MetersPerWorldUnit;
        const float groundWorldHeight = atmosphere.GroundWorldHeight;
        const float windDirection = atmosphere.WindDirectionDegrees;
        atmosphere = profile.Atmosphere;
        atmosphere.MetersPerWorldUnit = metersPerWorldUnit;
        atmosphere.GroundWorldHeight = groundWorldHeight;
        atmosphere.WindDirectionDegrees = windDirection;

        const uint32_t seed = model.Seed;
        model = profile.Model;
        model.Seed = seed;
        model.Enabled = true;
    }

    int MatchingCloudProfile(const AtmosphereSettings& atmosphere, const CloudModelSettings& model)
    {
        const std::vector<CloudProfile>& profiles = CloudProfiles();
        for (size_t index = 0; index < profiles.size(); ++index)
        {
            if (SameAtmosphere(atmosphere, profiles[index].Atmosphere) && SameModel(model, profiles[index].Model))
            {
                return static_cast<int>(index);
            }
        }
        return -1;
    }

    JmaTokyoMonth TokyoMonthlyObservation(int month, std::optional<int> year)
    {
        if (month < 1 || month > MonthsPerYear || (year && (*year < JmaTokyoFirstYear || *year > JmaTokyoLastYear)))
        {
            return {};
        }

        std::array<int, 5> sums{};
        std::array<int, 5> counts{};
        for (int currentYear = year.value_or(JmaTokyoFirstYear); currentYear <= year.value_or(JmaTokyoLastYear); ++currentYear)
        {
            const auto& values = TokyoObservations[(currentYear - JmaTokyoFirstYear) * MonthsPerYear + month - 1];
            for (size_t field = 0; field < values.size(); ++field)
            {
                if (values[field] != MissingObservation)
                {
                    sums[field] += values[field];
                    ++counts[field];
                }
            }
        }

        const auto mean = [&](size_t field, float unitScale) -> std::optional<float> {
            if (counts[field] == 0)
            {
                return std::nullopt;
            }
            return sums[field] * unitScale / counts[field];
        };
        return {mean(0, 0.1f), mean(1, 0.1f), mean(2, 0.1f), mean(3, 0.1f), mean(4, 1.0f)};
    }

    void ApplyTokyoMonthlyObservation(const JmaTokyoMonth& observation, AtmosphereSettings& atmosphere)
    {
        atmosphere.SurfaceTemperatureCelsius = observation.TemperatureCelsius.value_or(atmosphere.SurfaceTemperatureCelsius);
        atmosphere.SurfacePressureHectopascals = observation.StationPressureHectopascals.value_or(atmosphere.SurfacePressureHectopascals);
        atmosphere.SurfaceRelativeHumidityPercent = observation.RelativeHumidityPercent.value_or(atmosphere.SurfaceRelativeHumidityPercent);
        atmosphere.WindSpeedMetersPerSecond = observation.WindSpeedMetersPerSecond.value_or(atmosphere.WindSpeedMetersPerSecond);
        atmosphere.Validate();
    }
}
