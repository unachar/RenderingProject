#include "cloudsimulation.h"

#include "science/core/backgroundwork.h"
#include "science/core/unitsystem.h"
#include "science/matter/substancedatabase.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>

namespace Science
{
    namespace
    {

        // ---- 数値スキームの設定（物性値ではない）
        constexpr double MaxTimeStepSeconds = 5.0;
        // スピンアップ中の上限。熱気泡が育つまでの過渡は表示しないので、精度より速さを取る。
        // セミラグランジュ移流は無条件安定で、拡散の上限は刻みから決め、降水の落下は分割するので、
        // 安定性を決めるのは浮力振動（N Δt ≲ 1、対流圏で N ≈ 0.01–0.02 /s）で、12 s なら十分小さい。
        constexpr double SpinUpMaxTimeStepSeconds = 12.0;
        constexpr double MinTimeStepSeconds = 0.25;
        constexpr double AdvectiveCourantLimit = 1.5; // セミラグランジュ法は無条件安定。精度のための上限
        constexpr int PressureIterations = 60;
        constexpr double OverRelaxation = 1.7;
        constexpr double SpongeStartFraction = 0.75;
        constexpr double SpongeTimescaleSeconds = 200.0;
        // 水平平均の風を基本場の風へ戻す時定数。LES の大規模強制（地衡風への緩和）でよく使う 30 分程度。
        constexpr double LargeScaleWindTimescaleSeconds = 1800.0;
        constexpr double SurfaceNoiseKelvin = 0.02;   // 対称性を破る地表の温度ゆらぎ
        constexpr double MaxPendingSeconds = 120.0;
        constexpr double JobBudgetMilliseconds = 80.0;
        // スピンアップ中は途中経過を表示しないので、1 回の Job を長くして Job の合間の待ち時間を減らす。
        constexpr double SpinUpBudgetMilliseconds = 1000.0;

        // ---- Kessler 微物理の係数（Klemp & Wilhelmson 1978、WRF module_mp_kessler と同じ値）
        constexpr double AutoconversionRate = 1.0e-3;      // k₁ [1/s]
        constexpr double AutoconversionThreshold = 1.0e-3; // a [kg/kg]
        constexpr double AccretionRate = 2.2;              // k₂ [1/s]
        // ---- 光学
        constexpr double DropletSpectralRatio = 0.80; // k = r_v³ / r_e³（海洋性、Martin et al. 1994）
        constexpr double MarshallPalmerIntercept = 8.0e6; // N₀ [1/m⁴]（Marshall & Palmer 1948）
        constexpr double CloudWaterThreshold = 1.0e-5;    // 雲の有無の判定 [kg/kg]
        // ---- 氷相のバルク近似。数濃度を予報せず、雲氷と降水性の雪を区別する。
        constexpr double FreezingKelvin = 273.15;
        constexpr double HomogeneousFreezingKelvin = 235.15;
        constexpr double IceNucleationOnsetKelvin = 263.15;
        constexpr double IceDepositionTimescale = 60.0;  // s、未解像の結晶成長を緩和で近似
        constexpr double IceToSnowTimescale = 600.0;    // s、凝集の仮定値
        constexpr double IceToSnowThreshold = 1.0e-4;   // kg/kg、凝集の仮定値
        constexpr double IceEffectiveRadiusMeters = 30.0e-6;
        constexpr double IceDensity = 917.0;            // kg/m³
        constexpr double RainFreezingTimescale = 600.0; // 過冷却の雨が凍る時定数 [s]（仮定値）
        constexpr double SnowMeltingTimescale = 600.0;  // 雪が融ける時定数 [s]（仮定値）
        constexpr double SnowFallSpeed = 1.0;           // m/s（非雲粒付着の集合体、Locatelli & Hobbs 1974）
        constexpr double SnowIntercept = 3.0e6;         // N₀s [1/m⁴]（Lin et al. 1983）
        constexpr double SnowBulkDensity = 100.0;       // ρ_s [kg/m³]（Lin et al. 1983）
        // ---- 地表の水循環
        constexpr double DegreeDayFactor = 4.0 / 86400.0; // 積雪の融解 [kg/(m²·s·K)]（雪の典型値 3–5 mm/(日·K)、Hock 2003）
        constexpr double SoilStressFraction = 0.75;        // 蒸発効率 β = W / (0.75 W_fc)（Manabe 1969）
        // ---- 視程
        constexpr double KoschmiederConstant = 3.912; // V = 3.912 / σ（コントラスト閾値 2 %）
        constexpr double FogVisibilityMeters = 1000.0;

        double LatentHeatOfFusion()
        {
            return 333.6e3; // J/kg（CRC。scientificmaterial.cpp の水と同じ値）
        }

        double SaturationSpecificHumidityOverIce(double temperature, double pressure)
        {
            // Murphy & Koop (2005), Eq. (7). 氷点より上では残存する雪に液面の平衡値を使う。
            if (temperature >= FreezingKelvin)
            {
                return SubstanceDatabase::SaturationSpecificHumidity(temperature, pressure);
            }
            const double vaporPressure = std::exp(9.550426 - 5723.265 / temperature +
                                                  3.53068 * std::log(temperature) - 0.00728332 * temperature);
            const double epsilon = SubstanceDatabase::MolecularWeightRatio();
            return epsilon * vaporPressure / (pressure - (1.0 - epsilon) * vaporPressure);
        }

        // z 方向の各スライスを並列に処理する。格子の大きさは設定で変わるので、スライス数を受け取る。
        // 全コアを通常優先度で埋めると主スレッドが周期的に止まるため、低優先度の常駐スレッドで分担する。
        template <class Function>
        void ParallelForSlices(int sliceCount, Function&& function)
        {
            const std::function<void(int)> body = [&function](int slice) { function(slice); };
            BackgroundParallelFor::Get().Run(sliceCount, body);
        }

        uint16_t FloatToHalf(float value)
        {
            uint32_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            const uint32_t sign = (bits >> 16) & 0x8000u;
            const int exponent = static_cast<int>((bits >> 23) & 0xffu) - 127 + 15;
            uint32_t mantissa = bits & 0x7fffffu;
            if (exponent <= 0)
            {
                if (exponent < -10)
                {
                    return static_cast<uint16_t>(sign);
                }
                mantissa |= 0x800000u;
                const int shift = 14 - exponent;
                uint32_t half = mantissa >> shift;
                if ((mantissa >> (shift - 1)) & 1u)
                {
                    ++half;
                }
                return static_cast<uint16_t>(sign | half);
            }
            if (exponent >= 31)
            {
                return static_cast<uint16_t>(sign | 0x7c00u);
            }
            uint32_t half = sign | (static_cast<uint32_t>(exponent) << 10) | (mantissa >> 13);
            if (mantissa & 0x1000u)
            {
                ++half; // 最近接への丸め（繰り上がりで指数が増えても正しい値になる）
            }
            return static_cast<uint16_t>(half);
        }

        double Heterogeneous(const std::vector<float>& pattern, int sizeX, int x, int z)
        {
            return pattern.empty() ? 1.0 : pattern[static_cast<size_t>(z) * sizeX + x];
        }
    }

    void CloudModelSettings::Validate()
    {
        const auto bounded = [](float value, float fallback, float low, float high) {
            return std::clamp(std::isfinite(value) ? value : fallback, low, high);
        };
        DomainWidthMeters = bounded(DomainWidthMeters, 6400.0f, 640.0f, 25600.0f);
        SurfaceHeterogeneity = bounded(SurfaceHeterogeneity, 0.5f, 0.0f, 1.0f);
        SpinUpMinutes = bounded(SpinUpMinutes, 20.0f, 0.0f, 120.0f);
        FieldCapacityMillimeters = bounded(FieldCapacityMillimeters, 150.0f, 1.0f, 1000.0f);
        InitialSoilWaterMillimeters = bounded(InitialSoilWaterMillimeters, 100.0f, 0.0f, FieldCapacityMillimeters);
        // 鉛直セル数（3/4）が整数になり、並列化の単位がそろうよう 16 の倍数に丸める。
        HorizontalCells = std::clamp((HorizontalCells + 8) / 16 * 16, MinHorizontalCells, MaxHorizontalCells);
    }

    CloudSimulation::CloudSimulation(const AtmosphereSettings& atmosphere, const CloudModelSettings& model)
        : m_AtmosphereSource(atmosphere), m_ModelSource(model)
    {
        // 格子は最初の計算ジョブの初期化で、設定の解像度に合わせて確保する。
    }

    // 格子の大きさが変わったときだけ、すべての場を作り直す（計算スレッドから呼ぶ）。
    void CloudSimulation::ResizeGrid(int sizeX, int sizeY, int sizeZ)
    {
        if (sizeX == m_SizeX && sizeY == m_SizeY && sizeZ == m_SizeZ)
        {
            return;
        }
        m_SizeX = sizeX;
        m_SizeY = sizeY;
        m_SizeZ = sizeZ;
        m_VelocityX = ScientificField("速度 u", "m/s", sizeX, sizeY, sizeZ, 0.0f, 0.5f, 0.5f);
        m_VelocityY = ScientificField("速度 v（鉛直）", "m/s", sizeX, sizeY + 1, sizeZ, 0.5f, 0.0f, 0.5f);
        m_VelocityZ = ScientificField("速度 w", "m/s", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.0f);
        m_PotentialTemperature = ScientificField("温位偏差", "K", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_VaporMixing = ScientificField("比湿", "kg/kg", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_CloudWater = ScientificField("雲水", "kg/kg", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_CloudIce = ScientificField("雲氷", "kg/kg", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_RainWater = ScientificField("雨水", "kg/kg", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_Snow = ScientificField("雪", "kg/kg", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_Pressure = ScientificField("射影ポテンシャル", "m²/s", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
        m_Scratch = ScientificField("作業領域", "", sizeX, sizeY, sizeZ, 0.5f, 0.5f, 0.5f);
    }

    CloudSimulation::~CloudSimulation()
    {
        if (m_Job.valid())
        {
            m_Job.wait();
        }
    }

    void CloudSimulation::RequestReset()
    {
        m_ResetRequested = true;
    }

    void CloudSimulation::WaitForIdle()
    {
        if (m_Job.valid())
        {
            m_Job.wait();
        }
    }

    std::shared_ptr<const CloudFieldSnapshot> CloudSimulation::Snapshot() const
    {
        std::lock_guard lock(m_PublishMutex);
        return m_Snapshot;
    }

    CloudDiagnostics CloudSimulation::Diagnostics() const
    {
        std::lock_guard lock(m_PublishMutex);
        CloudDiagnostics diagnostics = m_Diagnostics;
        diagnostics.PendingSeconds += m_PendingSeconds;
        diagnostics.DroppedSeconds = m_DroppedSeconds;
        return diagnostics;
    }

    bool CloudSimulation::BaseStateChanged(const JobInput& previous, const JobInput& next)
    {
        const AtmosphereSettings& a = previous.Atmosphere;
        const AtmosphereSettings& b = next.Atmosphere;
        return a.SurfaceTemperatureCelsius != b.SurfaceTemperatureCelsius ||
               a.SurfacePressureHectopascals != b.SurfacePressureHectopascals ||
               a.SurfaceRelativeHumidityPercent != b.SurfaceRelativeHumidityPercent ||
               a.BoundaryLayerDepthMeters != b.BoundaryLayerDepthMeters ||
               a.FreeLapseRateKelvinPerKilometer != b.FreeLapseRateKelvinPerKilometer ||
               a.FreeRelativeHumidityPercent != b.FreeRelativeHumidityPercent ||
               a.InversionHeightMeters != b.InversionHeightMeters ||
               a.InversionStrengthKelvin != b.InversionStrengthKelvin ||
               a.AboveInversionRelativeHumidityPercent != b.AboveInversionRelativeHumidityPercent ||
               a.AboveInversionLapseRateKelvinPerKilometer != b.AboveInversionLapseRateKelvinPerKilometer ||
               a.TropopauseHeightMeters != b.TropopauseHeightMeters ||
               previous.Model.DomainWidthMeters != next.Model.DomainWidthMeters ||
               previous.Model.HorizontalCells != next.Model.HorizontalCells ||
               previous.Model.ClosedWaterCycle != next.Model.ClosedWaterCycle ||
               previous.Model.InitialSoilWaterMillimeters != next.Model.InitialSoilWaterMillimeters ||
               previous.Model.FieldCapacityMillimeters != next.Model.FieldCapacityMillimeters ||
               previous.Model.SurfaceHeterogeneity != next.Model.SurfaceHeterogeneity ||
               previous.Model.Seed != next.Model.Seed;
    }

    void CloudSimulation::Advance(double simulatedSeconds)
    {
        if (!m_ModelSource.Enabled)
        {
            m_PendingSeconds = 0.0;
            return;
        }
        m_PendingSeconds += simulatedSeconds;
        if (m_Job.valid())
        {
            if (m_Job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            {
                // 計算が追いつかない間は物理時間を溜める。溜めすぎた分は捨て、描画の時間と大きくずれないようにする。
                if (m_PendingSeconds > MaxPendingSeconds)
                {
                    m_DroppedSeconds += m_PendingSeconds - MaxPendingSeconds;
                    m_PendingSeconds = MaxPendingSeconds;
                }
                return;
            }
            m_Job.get();
            m_PendingSeconds += m_JobLeftoverSeconds;
            m_JobLeftoverSeconds = 0.0;
        }

        JobInput input{m_AtmosphereSource, m_ModelSource, m_PendingSeconds, m_ResetRequested.exchange(false)};
        input.Atmosphere.Validate();
        input.Model.Validate();
        if (m_HasLaunched && BaseStateChanged(m_LastLaunched, input))
        {
            input.Reset = true;
        }
        if (input.Reset)
        {
            m_DroppedSeconds = 0.0;
            input.SimulatedSeconds = 0.0;
        }
        m_LastLaunched = input;
        m_HasLaunched = true;
        m_PendingSeconds = 0.0;
        m_Job = std::async(std::launch::async, [this, input] {
            const ScopedBackgroundPriority priority;
            RunJob(input);
        });
    }

    void CloudSimulation::RunJob(JobInput input)
    {
        const auto start = std::chrono::steady_clock::now();
        double remaining = input.SimulatedSeconds;
        if (input.Reset || !m_Initialized)
        {
            Initialize(input);
            remaining += input.Model.SpinUpMinutes * 60.0;
        }
        const bool spinningUp = remaining > MaxPendingSeconds;
        const double budget = spinningUp ? SpinUpBudgetMilliseconds : JobBudgetMilliseconds;
        while (remaining > 0.0)
        {
            const bool spinUpStep = remaining > MaxPendingSeconds;
            const double stable = StableTimeStep(spinUpStep ? SpinUpMaxTimeStepSeconds : MaxTimeStepSeconds);
            // 端数が小さすぎる場合は次の Job へ回し、極端に短い刻みを避ける。
            if (remaining < stable * 0.25)
            {
                break;
            }
            const double timeStep = std::min(stable, remaining);
            const auto stepStart = std::chrono::steady_clock::now();
            Step(timeStep, input.Atmosphere);
            const auto stepEnd = std::chrono::steady_clock::now();
            m_LastStepMilliseconds = std::chrono::duration<double, std::milli>(stepEnd - stepStart).count();
            remaining -= timeStep;
            if (std::chrono::duration<double, std::milli>(stepEnd - start).count() > budget)
            {
                break;
            }
        }
        m_JobLeftoverSeconds = std::max(remaining, 0.0);
        Publish(input.Atmosphere);
        std::lock_guard lock(m_PublishMutex);
        m_Diagnostics.LastJobMilliseconds =
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        m_Diagnostics.PendingSeconds = m_JobLeftoverSeconds;
        m_Diagnostics.SpinningUp = m_JobLeftoverSeconds > MaxPendingSeconds;
    }

    void CloudSimulation::Initialize(const JobInput& input)
    {
        ResizeGrid(input.Model.HorizontalCells, input.Model.VerticalCells(), input.Model.HorizontalCells);
        m_CellMeters = input.Model.CellMeters();
        const AtmosphereProfile profile(input.Atmosphere);
        m_Base.resize(m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            const AtmosphereSample sample = profile.At((y + 0.5) * m_CellMeters);
            m_Base[y] = {sample.TemperatureKelvin, sample.PressurePascals,     sample.DensityKilogramsPerCubicMeter,
                         sample.PotentialTemperatureKelvin, sample.ExnerFunction, sample.SpecificHumidity,
                         0.0,                               0.0};
        }
        m_UpperFaceDensityRatio.assign(m_SizeY, 0.0f);
        m_LowerFaceDensityRatio.assign(m_SizeY, 0.0f);
        for (int y = 1; y < m_SizeY; ++y)
        {
            const double faceDensity = profile.At(y * m_CellMeters).DensityKilogramsPerCubicMeter;
            m_UpperFaceDensityRatio[y - 1] = static_cast<float>(faceDensity / m_Base[y - 1].Density);
            m_LowerFaceDensityRatio[y] = static_cast<float>(faceDensity / m_Base[y].Density);
        }
        SetBaseWind(input.Atmosphere);

        m_Random.seed(input.Model.Seed);
        m_VelocityY.Fill(0.0f);
        // 水平風は基本場の風（鉛直シア）から始める。
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    m_VelocityX.At(x, y, z) = static_cast<float>(m_Base[y].WindX);
                    m_VelocityZ.At(x, y, z) = static_cast<float>(m_Base[y].WindZ);
                }
            }
        }
        m_Pressure.Fill(0.0f);
        m_CloudWater.Fill(0.0f);
        m_CloudIce.Fill(0.0f);
        m_RainWater.Fill(0.0f);
        m_Snow.Fill(0.0f);
        m_PotentialTemperature.Fill(0.0f);
        m_ClosedWaterCycle = input.Model.ClosedWaterCycle;
        m_FieldCapacity = input.Model.FieldCapacityMillimeters; // 1 mm = 1 kg/m²
        m_SoilWater.assign(static_cast<size_t>(m_SizeX) * m_SizeZ, input.Model.InitialSoilWaterMillimeters);
        m_Snowpack.assign(static_cast<size_t>(m_SizeX) * m_SizeZ, 0.0);
        std::uniform_real_distribution<float> perturbation(-0.1f, 0.1f);
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    m_VaporMixing.At(x, y, z) = static_cast<float>(m_Base[y].SpecificHumidity);
                    if (y < 3)
                    {
                        m_PotentialTemperature.At(x, y, z) = perturbation(m_Random);
                    }
                }
            }
        }

        // 地表の不均一さ：周期境界に合う低波数のフーリエモードを重ねる（平均 1、非負）。
        m_SurfacePattern.assign(static_cast<size_t>(m_SizeX) * m_SizeZ, 1.0f);
        if (input.Model.SurfaceHeterogeneity > 0.0f)
        {
            std::uniform_real_distribution<double> phase(0.0, 2.0 * Units::Pi);
            struct Mode
            {
                int Kx, Kz;
                double Phase, Amplitude;
            };
            std::vector<Mode> modes;
            for (int kx = -4; kx <= 4; ++kx)
            {
                for (int kz = 0; kz <= 4; ++kz)
                {
                    const double wavenumber = std::sqrt(double(kx * kx + kz * kz));
                    if (wavenumber < 1.0 || wavenumber > 4.5 || (kz == 0 && kx < 0))
                    {
                        continue;
                    }
                    modes.push_back({kx, kz, phase(m_Random), 1.0 / wavenumber});
                }
            }
            std::vector<double> values(m_SurfacePattern.size(), 0.0);
            double peak = 0.0;
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    double value = 0.0;
                    for (const Mode& mode : modes)
                    {
                        value += mode.Amplitude *
                                 std::cos(2.0 * Units::Pi * (mode.Kx * (x + 0.5) / m_SizeX + mode.Kz * (z + 0.5) / m_SizeZ) + mode.Phase);
                    }
                    values[static_cast<size_t>(z) * m_SizeX + x] = value;
                    peak = std::max(peak, std::fabs(value));
                }
            }
            double sum = 0.0;
            for (size_t index = 0; index < values.size(); ++index)
            {
                const double normalized = peak > 0.0 ? values[index] / peak : 0.0;
                m_SurfacePattern[index] =
                    static_cast<float>(std::max(0.0, 1.0 + input.Model.SurfaceHeterogeneity * normalized));
                sum += m_SurfacePattern[index];
            }
            // 非負に切った分を戻し、領域平均のフラックスを設定値に一致させる。
            const float scale = static_cast<float>(values.size() / std::max(sum, 1e-9));
            for (float& value : m_SurfacePattern)
            {
                value *= scale;
            }
        }

        m_Time = 0.0;
        m_Precipitation = 0.0;
        m_Snowfall = 0.0;
        m_LastDivergence = 0.0;
        m_Water.Reset(TotalWaterKilograms());
        m_Initialized = true;
    }

    double CloudSimulation::StableTimeStep(double maxTimeStep) const
    {
        float maximum = 0.0f;
        for (const ScientificField* field : {&m_VelocityX, &m_VelocityY, &m_VelocityZ})
        {
            for (float value : field->Values())
            {
                maximum = std::max(maximum, std::fabs(value));
            }
        }
        if (maximum <= 0.0f)
        {
            return maxTimeStep;
        }
        return std::clamp(AdvectiveCourantLimit * m_CellMeters / maximum, MinTimeStepSeconds, maxTimeStep);
    }

    void CloudSimulation::SampleVelocity(float x, float y, float z, float& u, float& v, float& w) const
    {
        u = m_VelocityX.Sample(x, y, z);
        v = m_VelocityY.Sample(x, y, z);
        w = m_VelocityZ.Sample(x, y, z);
    }

    // 一般風と一緒に動く座標系なので、地表の風は 0。上空ほど風下へ向かう風が強まり、シア層の上端より上は一定。
    // 毎ステップ設定から作り直し、風のシアを変えてもモデルをやり直さずに大規模強制だけを切り替える。
    void CloudSimulation::SetBaseWind(const AtmosphereSettings& atmosphere)
    {
        const double direction = atmosphere.WindDirectionDegrees * Units::Pi / 180.0;
        const double shearTop = std::max<double>(atmosphere.ShearLayerTopMeters, 1.0);
        for (int y = 0; y < m_SizeY; ++y)
        {
            const double height = (y + 0.5) * m_CellMeters;
            const double speed = atmosphere.WindShearMetersPerSecond * std::min(height / shearTop, 1.0);
            m_Base[y].WindX = speed * std::cos(direction);
            m_Base[y].WindZ = speed * std::sin(direction);
        }
    }

    void CloudSimulation::Step(double timeStep, const AtmosphereSettings& atmosphere)
    {
        SetBaseWind(atmosphere);
        Advect(timeStep);
        ApplyTurbulentMixing(timeStep);
        ApplySurfaceAndRadiation(timeStep, atmosphere);
        ApplyMicrophysics(timeStep);
        SedimentPrecipitation(timeStep);
        ApplyBuoyancy(timeStep);
        ApplyLargeScaleWind(timeStep);
        ApplySponge(timeStep);
        Project();
        m_Time += timeStep;
        m_LastTimeStep = timeStep;
    }

    void CloudSimulation::Advect(double timeStep)
    {
        // 全ての量を同じ（移流前の）速度場で運ぶ。RK2（中点法）で出発点をたどり、三線形補間で値を取る。
        const float cellsPerMeter = static_cast<float>(1.0 / m_CellMeters);
        const float dt = static_cast<float>(timeStep);
        // 温位は基本場からの偏差 θ' で持つが、保存されるのは全温位 θ₀(y) + θ' なので、
        // 出発点の基本場を足して運び、到着点の基本場を引く（成層による −w ∂θ₀/∂z の項がここで入る）。
        std::vector<float> basePotentialTemperature(m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            basePotentialTemperature[y] = static_cast<float>(m_Base[y].PotentialTemperature);
        }
        const auto baseAt = [&](float gridY) {
            const float position = std::clamp(gridY - 0.5f, 0.0f, static_cast<float>(m_SizeY - 1));
            const int lower = std::min(static_cast<int>(position), m_SizeY - 2);
            const float t = position - lower;
            return basePotentialTemperature[lower] + (basePotentialTemperature[lower + 1] - basePotentialTemperature[lower]) * t;
        };
        // 格子座標 p から RK2（中点法）で 1 ステップ前の出発点をたどる。
        const auto departurePoint = [&](float px, float py, float pz, float& dx, float& dy, float& dz) {
            float u, v, w;
            SampleVelocity(px, py, pz, u, v, w);
            const float mx = px - 0.5f * dt * u * cellsPerMeter;
            const float my = py - 0.5f * dt * v * cellsPerMeter;
            const float mz = pz - 0.5f * dt * w * cellsPerMeter;
            SampleVelocity(mx, my, mz, u, v, w);
            dx = px - dt * u * cellsPerMeter;
            dy = py - dt * v * cellsPerMeter;
            dz = pz - dt * w * cellsPerMeter;
        };
        // 速度の各成分は格子の面に置くので、成分ごとに出発点を求める。
        const auto advect = [&](const ScientificField& source, float offsetX, float offsetY, float offsetZ, int sizeY) {
            std::vector<float> result(source.Values().size());
            ParallelForSlices(m_SizeZ, [&](int z) {
                for (int y = 0; y < sizeY; ++y)
                {
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        float dx, dy, dz;
                        departurePoint(x + offsetX, y + offsetY, z + offsetZ, dx, dy, dz);
                        result[source.Index(x, y, z)] = source.Sample(dx, dy, dz);
                    }
                }
            });
            return result;
        };
        // 格子の中心に置く量（温位・水蒸気・雲水・雨・雪）は出発点が同じなので、一度だけ求めて使い回す。
        // 出発点の計算（速度の補間 6 回）が移流の大半を占めるため、量ごとに求め直すより大幅に速い。
        const size_t cellCount = static_cast<size_t>(m_SizeX) * m_SizeY * m_SizeZ;
        std::vector<float> departureX(cellCount), departureY(cellCount), departureZ(cellCount);
        ParallelForSlices(m_SizeZ, [&](int z) {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const size_t index = m_Scratch.Index(x, y, z);
                    departurePoint(x + 0.5f, y + 0.5f, z + 0.5f, departureX[index], departureY[index], departureZ[index]);
                }
            }
        });
        const auto advectCentered = [&](const ScientificField& source, bool addBaseState = false) {
            std::vector<float> result(source.Values().size());
            ParallelForSlices(m_SizeZ, [&](int z) {
                for (int y = 0; y < m_SizeY; ++y)
                {
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        const size_t index = source.Index(x, y, z);
                        float value = source.Sample(departureX[index], departureY[index], departureZ[index]);
                        if (addBaseState)
                        {
                            value += baseAt(departureY[index]) - basePotentialTemperature[y];
                        }
                        result[index] = value;
                    }
                }
            });
            return result;
        };

        // セミラグランジュ移流は保存形でないため、移流の前後で各物質の総量を測り、大域的な質量補正をかける
        // （Priestley 1993, Mon. Wea. Rev. 121, 621 の考え方を一様な倍率に簡略化）。
        const auto densityWeightedSum = [&](const std::vector<float>& values) {
            double total = 0.0;
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int y = 0; y < m_SizeY; ++y)
                {
                    double row = 0.0;
                    const size_t start = m_Scratch.Index(0, y, z);
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        row += values[start + x];
                    }
                    total += row * m_Base[y].Density;
                }
            }
            return total;
        };
        const auto restoreTotal = [&](std::vector<float>& values, double target) {
            const double current = densityWeightedSum(values);
            if (current > 0.0 && target > 0.0)
            {
                const float scale = static_cast<float>(target / current);
                for (float& value : values)
                {
                    value *= scale;
                }
            }
        };
        const auto restoreMean = [&](std::vector<float>& values, double target) {
            double massSum = 0.0;
            for (int y = 0; y < m_SizeY; ++y)
            {
                massSum += m_Base[y].Density * m_SizeX * m_SizeZ;
            }
            const float shift = static_cast<float>((target - densityWeightedSum(values)) / massSum);
            for (float& value : values)
            {
                value += shift;
            }
        };
        const double vaporBefore = densityWeightedSum(m_VaporMixing.Values());
        const double cloudBefore = densityWeightedSum(m_CloudWater.Values());
        const double iceBefore = densityWeightedSum(m_CloudIce.Values());
        const double rainBefore = densityWeightedSum(m_RainWater.Values());
        const double snowBefore = densityWeightedSum(m_Snow.Values());
        const double thetaBefore = densityWeightedSum(m_PotentialTemperature.Values());

        auto velocityX = advect(m_VelocityX, 0.0f, 0.5f, 0.5f, m_SizeY);
        auto velocityY = advect(m_VelocityY, 0.5f, 0.0f, 0.5f, m_SizeY + 1);
        auto velocityZ = advect(m_VelocityZ, 0.5f, 0.5f, 0.0f, m_SizeY);
        auto temperature = advectCentered(m_PotentialTemperature, true);
        auto vapor = advectCentered(m_VaporMixing);
        auto cloud = advectCentered(m_CloudWater);
        auto rain = advectCentered(m_RainWater);
        auto snow = advectCentered(m_Snow);
        restoreTotal(vapor, vaporBefore);
        restoreTotal(cloud, cloudBefore);
        if (iceBefore > 0.0)
        {
            auto ice = advectCentered(m_CloudIce);
            restoreTotal(ice, iceBefore);
            m_CloudIce.Values().swap(ice);
        }
        restoreTotal(rain, rainBefore);
        restoreTotal(snow, snowBefore);
        restoreMean(temperature, thetaBefore);
        m_VelocityX.Values().swap(velocityX);
        m_VelocityY.Values().swap(velocityY);
        m_VelocityZ.Values().swap(velocityZ);
        m_PotentialTemperature.Values().swap(temperature);
        m_VaporMixing.Values().swap(vapor);
        m_CloudWater.Values().swap(cloud);
        m_RainWater.Values().swap(rain);
        m_Snow.Values().swap(snow);
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                m_VelocityY.At(x, 0, z) = 0.0f; // 地表と上端の滑り壁
                m_VelocityY.At(x, m_SizeY, z) = 0.0f;
            }
        }
    }

    void CloudSimulation::ApplyTurbulentMixing(double timeStep)
    {
        // Smagorinsky–Lilly のサブグリッド渦粘性 ν = (C_s Δ)² |S| で、格子より小さい乱流による混合を表す。
        // 応力の発散は ν∇² で近似し、スカラーは乱流プラントル数 1/3 で拡散する（Deardorff 1972 の値）。
        constexpr double SmagorinskyConstant = 0.18;
        constexpr double TurbulentPrandtl = 1.0 / 3.0;
        const double h = m_CellMeters;
        const double inverseTwoH = 0.5 / h;
        // 陽解法の拡散の安定条件 ν_scalar Δt / h² ≤ 1/6 を満たすよう上限を設ける。
        const double viscosityLimit = TurbulentPrandtl * h * h / (6.0 * timeStep);

        ScientificField centerU("u（中心）", "m/s", m_SizeX, m_SizeY, m_SizeZ, 0.5f, 0.5f, 0.5f);
        ScientificField centerV("v（中心）", "m/s", m_SizeX, m_SizeY, m_SizeZ, 0.5f, 0.5f, 0.5f);
        ScientificField centerW("w（中心）", "m/s", m_SizeX, m_SizeY, m_SizeZ, 0.5f, 0.5f, 0.5f);
        ParallelForSlices(m_SizeZ, [&](int z) {
            const int nextZ = ScientificField::Wrap(z + 1, m_SizeZ);
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const int nextX = ScientificField::Wrap(x + 1, m_SizeX);
                    centerU.At(x, y, z) = 0.5f * (m_VelocityX.At(x, y, z) + m_VelocityX.At(nextX, y, z));
                    centerV.At(x, y, z) = 0.5f * (m_VelocityY.At(x, y, z) + m_VelocityY.At(x, y + 1, z));
                    centerW.At(x, y, z) = 0.5f * (m_VelocityZ.At(x, y, z) + m_VelocityZ.At(x, y, nextZ));
                }
            }
        });

        auto& viscosity = m_Scratch;
        ParallelForSlices(m_SizeZ, [&](int z) {
            for (int y = 0; y < m_SizeY; ++y)
            {
                const int below = std::max(y - 1, 0);
                const int above = std::min(y + 1, m_SizeY - 1);
                const double verticalScale = 1.0 / ((above - below) * h);
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const auto gradient = [&](const ScientificField& field, double result[3]) {
                        result[0] = (field.AtWrapped(x + 1, y, z) - field.AtWrapped(x - 1, y, z)) * inverseTwoH;
                        result[1] = (field.At(x, above, z) - field.At(x, below, z)) * verticalScale;
                        result[2] = (field.AtWrapped(x, y, z + 1) - field.AtWrapped(x, y, z - 1)) * inverseTwoH;
                    };
                    double du[3], dv[3], dw[3];
                    gradient(centerU, du);
                    gradient(centerV, dv);
                    gradient(centerW, dw);
                    // 対角成分は MAC 格子の差分でそのまま求まる。
                    du[0] = (m_VelocityX.AtWrapped(x + 1, y, z) - m_VelocityX.At(x, y, z)) / h;
                    dv[1] = (m_VelocityY.At(x, y + 1, z) - m_VelocityY.At(x, y, z)) / h;
                    dw[2] = (m_VelocityZ.AtWrapped(x, y, z + 1) - m_VelocityZ.At(x, y, z)) / h;
                    const double sxy = 0.5 * (du[1] + dv[0]);
                    const double sxz = 0.5 * (du[2] + dw[0]);
                    const double syz = 0.5 * (dv[2] + dw[1]);
                    const double strain = std::sqrt(
                        2.0 * (du[0] * du[0] + dv[1] * dv[1] + dw[2] * dw[2] + 2.0 * (sxy * sxy + sxz * sxz + syz * syz)));
                    const double value = SmagorinskyConstant * h * SmagorinskyConstant * h * strain;
                    viscosity.At(x, y, z) = static_cast<float>(std::min(value, viscosityLimit));
                }
            }
        });

        const float dtOverHSquared = static_cast<float>(timeStep / (h * h));
        const float scalarFactor = static_cast<float>(1.0 / TurbulentPrandtl);
        const auto diffuse = [&](ScientificField& field, float offsetX, float offsetY, float offsetZ, int firstY,
                                 int endY, float factor) {
            const int sizeY = field.SizeY();
            std::vector<float> result = field.Values();
            ParallelForSlices(m_SizeZ, [&](int z) {
                for (int y = firstY; y < endY; ++y)
                {
                    const int below = std::max(y - 1, 0);
                    const int above = std::min(y + 1, sizeY - 1);
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        const float center = field.At(x, y, z);
                        // 上下の端は勾配 0（断熱・滑り）として、外側の値を中心値で置き換える。
                        const float laplacian = field.AtWrapped(x - 1, y, z) + field.AtWrapped(x + 1, y, z) +
                                                field.At(x, below, z) + field.At(x, above, z) +
                                                field.AtWrapped(x, y, z - 1) + field.AtWrapped(x, y, z + 1) - 6.0f * center;
                        const float nu = viscosity.Sample(x + offsetX, y + offsetY, z + offsetZ) * factor;
                        result[field.Index(x, y, z)] = center + dtOverHSquared * nu * laplacian;
                    }
                }
            });
            field.Values().swap(result);
        };
        diffuse(m_VelocityX, 0.0f, 0.5f, 0.5f, 0, m_SizeY, 1.0f);
        diffuse(m_VelocityY, 0.5f, 0.0f, 0.5f, 1, m_SizeY, 1.0f);
        diffuse(m_VelocityZ, 0.5f, 0.5f, 0.0f, 0, m_SizeY, 1.0f);

        // スカラーは保存形 ∂(ρf)/∂t = ∇·(ρ ν_t ∇f) で拡散し、密度で重み付けした総量を厳密に保つ。
        // 温位は全温位 θ₀ + θ' の勾配で拡散する（base に基本場を渡す）。
        const auto diffuseScalar = [&](ScientificField& field, const std::vector<float>* base = nullptr) {
            const auto baseOf = [&](int y) {
                return base ? (*base)[y] : 0.0f;
            };
            std::vector<float> result = field.Values();
            ParallelForSlices(m_SizeZ, [&](int z) {
                for (int y = 0; y < m_SizeY; ++y)
                {
                    const double density = m_Base[y].Density;
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        const float center = field.At(x, y, z);
                        const float nu = viscosity.At(x, y, z);
                        const auto face = [&](float neighborValue, float neighborNu, double faceDensity) {
                            return faceDensity * 0.5 * (nu + neighborNu) * (neighborValue - center);
                        };
                        double flux = density * (face(field.AtWrapped(x - 1, y, z), viscosity.AtWrapped(x - 1, y, z), 1.0) +
                                                 face(field.AtWrapped(x + 1, y, z), viscosity.AtWrapped(x + 1, y, z), 1.0) +
                                                 face(field.AtWrapped(x, y, z - 1), viscosity.AtWrapped(x, y, z - 1), 1.0) +
                                                 face(field.AtWrapped(x, y, z + 1), viscosity.AtWrapped(x, y, z + 1), 1.0));
                        if (y > 0)
                        {
                            flux += face(field.At(x, y - 1, z) + baseOf(y - 1) - baseOf(y), viscosity.At(x, y - 1, z),
                                         0.5 * (density + m_Base[y - 1].Density));
                        }
                        if (y < m_SizeY - 1)
                        {
                            flux += face(field.At(x, y + 1, z) + baseOf(y + 1) - baseOf(y), viscosity.At(x, y + 1, z),
                                         0.5 * (density + m_Base[y + 1].Density));
                        }
                        result[field.Index(x, y, z)] =
                            center + static_cast<float>(dtOverHSquared * scalarFactor * flux / density);
                    }
                }
            });
            field.Values().swap(result);
        };
        std::vector<float> basePotentialTemperature(m_SizeY);
        for (int y = 0; y < m_SizeY; ++y)
        {
            basePotentialTemperature[y] = static_cast<float>(m_Base[y].PotentialTemperature);
        }
        diffuseScalar(m_PotentialTemperature, &basePotentialTemperature);
        diffuseScalar(m_VaporMixing);
        diffuseScalar(m_CloudWater);
        diffuseScalar(m_CloudIce);
        diffuseScalar(m_RainWater);
        diffuseScalar(m_Snow);
    }

    void CloudSimulation::ApplySurfaceAndRadiation(double timeStep, const AtmosphereSettings& atmosphere)
    {
        const double heatCapacity = SubstanceDatabase::DryAirIsobaricHeatCapacity();
        const BaseLevel& surface = m_Base[0];
        const double latent = SubstanceDatabase::LatentHeatOfVaporization(surface.Temperature);
        // 地表フラックス [W/m²] を最下層セルの加熱率・水蒸気の供給率へ換算する。
        const double heating = atmosphere.SensibleHeatFluxWattsPerSquareMeter * timeStep /
                               (surface.Density * heatCapacity * m_CellMeters * surface.Exner);
        const double moistening =
            atmosphere.LatentHeatFluxWattsPerSquareMeter * timeStep / (surface.Density * latent * m_CellMeters);
        const double cooling = Units::KelvinPerDayToKelvinPerSecond(atmosphere.RadiativeCoolingKelvinPerDay) * timeStep;
        std::uniform_real_distribution<float> noise(static_cast<float>(-SurfaceNoiseKelvin),
                                                    static_cast<float>(SurfaceNoiseKelvin));
        // 最下層セルの比湿 1 あたりの水の量 [kg/m²]
        const double columnMassPerMixing = surface.Density * m_CellMeters;
        double suppliedPerArea = 0.0; // 大気へ入った水の総和 [kg/m²]（セル面積あたりの和）
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                const double pattern = Heterogeneous(m_SurfacePattern, m_SizeX, x, z);
                m_PotentialTemperature.At(x, 0, z) += static_cast<float>(heating * pattern) + noise(m_Random);
                float& vapor = m_VaporMixing.At(x, 0, z);
                double supply = moistening * pattern;
                const size_t column = static_cast<size_t>(z) * m_SizeX + x;
                if (m_ClosedWaterCycle && supply > 0.0)
                {
                    // 土壌が乾くほど蒸発しにくい（蒸発効率 β、Manabe 1969）。バケツにある分しか蒸発しない。
                    const double efficiency = std::min(1.0, m_SoilWater[column] / (SoilStressFraction * m_FieldCapacity));
                    supply = std::min(supply * efficiency, m_SoilWater[column] / columnMassPerMixing);
                }
                // 露の付着（負の潜熱フラックス）は、空気中にある水蒸気までしか取れない。
                supply = std::max(supply, -static_cast<double>(std::max(vapor, 0.0f)));
                vapor = static_cast<float>(vapor + supply);
                if (m_ClosedWaterCycle)
                {
                    // 容量を超えた分（露が多い場合）は降水の処理で表面流出として出す。
                    m_SoilWater[column] -= supply * columnMassPerMixing;
                }
                suppliedPerArea += supply * columnMassPerMixing;
            }
        }
        if (!m_ClosedWaterCycle)
        {
            // 地表は無限の水源：大気へ入った水は外部からの流入
            const double supplied = suppliedPerArea * m_CellMeters * m_CellMeters;
            if (supplied >= 0.0)
            {
                m_Water.AddInflow(supplied);
            }
            else
            {
                m_Water.AddOutflow(-supplied);
            }
        }

        // 積雪の融解（積算暖度法）。融けた水は土壌へ入る。
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                const size_t column = static_cast<size_t>(z) * m_SizeX + x;
                if (m_Snowpack[column] <= 0.0)
                {
                    continue;
                }
                const double airTemperature = (surface.PotentialTemperature + m_PotentialTemperature.At(x, 0, z)) * surface.Exner;
                const double melt = std::min(m_Snowpack[column],
                                             DegreeDayFactor * std::max(airTemperature - FreezingKelvin, 0.0) * timeStep);
                m_Snowpack[column] -= melt;
                m_SoilWater[column] += melt;
            }
        }

        // 長波放射による一様な冷却（雲の放射効果は扱わない）。
        for (int y = 0; y < m_SizeY; ++y)
        {
            const float decrease = static_cast<float>(cooling / m_Base[y].Exner);
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    m_PotentialTemperature.At(x, y, z) -= decrease;
                }
            }
        }
    }

    void CloudSimulation::ApplyMicrophysics(double timeStep)
    {
        const double heatCapacity = SubstanceDatabase::DryAirIsobaricHeatCapacity();
        const double vaporGasConstant = SubstanceDatabase::Get(SubstanceId::WaterVapor).SpecificGasConstant;
        ParallelForSlices(m_SizeZ, [&](int z) {
            for (int y = 0; y < m_SizeY; ++y)
            {
                const BaseLevel& base = m_Base[y];
                for (int x = 0; x < m_SizeX; ++x)
                {
                    double vapor = m_VaporMixing.At(x, y, z);
                    double cloud = std::max(0.0f, m_CloudWater.At(x, y, z));
                    double ice = std::max(0.0f, m_CloudIce.At(x, y, z));
                    double rain = std::max(0.0f, m_RainWater.At(x, y, z));
                    double snow = std::max(0.0f, m_Snow.At(x, y, z));
                    double theta = m_PotentialTemperature.At(x, y, z);
                    const double fusionHeating = LatentHeatOfFusion() / (heatCapacity * base.Exner);
                    const double temperatureBefore = (base.PotentialTemperature + theta) * base.Exner;
                    const bool freezing = temperatureBefore < FreezingKelvin;

                    // 雲水 → 降水：併合（暗に解く）と自動変換。WRF の Kessler 実装と同じ離散化。
                    if (cloud > 0.0)
                    {
                        const double remaining = cloud / (1.0 + AccretionRate * timeStep * std::pow(rain, 0.875));
                        const double autoconversion = AutoconversionRate * timeStep / (1.0 + AutoconversionRate * timeStep) *
                                                      std::max(remaining - AutoconversionThreshold, 0.0);
                        const double production = std::min(cloud - remaining + autoconversion, cloud);
                        cloud -= production;
                        rain += production;
                    }
                    // 過冷却の雨の凍結と、0 °C を超えた雪の融解（融解熱の出入りを温位へ返す）。
                    if (freezing && rain > 0.0)
                    {
                        const double limit = (FreezingKelvin - temperatureBefore) * heatCapacity / LatentHeatOfFusion();
                        const double frozen = std::min(limit, rain * std::min(1.0, timeStep / RainFreezingTimescale));
                        rain -= frozen;
                        snow += frozen;
                        theta += fusionHeating * frozen;
                    }
                    else if (!freezing && snow > 0.0)
                    {
                        // 融解熱で 0 °C より下げない量を上限にする。
                        const double limit = (temperatureBefore - FreezingKelvin) * heatCapacity / LatentHeatOfFusion();
                        const double melted = std::min(snow, limit * std::min(1.0, timeStep / SnowMeltingTimescale));
                        snow -= melted;
                        rain += melted;
                        theta -= fusionHeating * melted;
                    }

                    double temperature = (base.PotentialTemperature + theta) * base.Exner;
                    if (temperature > FreezingKelvin && ice > 0.0)
                    {
                        const double melted = std::min(ice, (temperature - FreezingKelvin) * heatCapacity / LatentHeatOfFusion());
                        ice -= melted;
                        cloud += melted;
                        theta -= fusionHeating * melted;
                    }

                    // 過冷却雲水は液面に対して飽和調節し、均質凍結域では氷相の調節を使う。
                    double saturation = 0.0;
                    double gamma = 0.0;
                    double latent = 0.0;
                    for (int iteration = 0; iteration < 2; ++iteration)
                    {
                        temperature = (base.PotentialTemperature + theta) * base.Exner;
                        if (temperature <= HomogeneousFreezingKelvin)
                        {
                            const double frozen = std::min(cloud, (HomogeneousFreezingKelvin - temperature) *
                                                                 heatCapacity / LatentHeatOfFusion());
                            cloud -= frozen;
                            ice += frozen;
                            theta += fusionHeating * frozen;
                            break;
                        }
                        latent = SubstanceDatabase::LatentHeatOfVaporization(temperature);
                        saturation = SubstanceDatabase::SaturationSpecificHumidity(temperature, base.Pressure);
                        gamma = latent * latent * saturation /
                                (heatCapacity * vaporGasConstant * temperature * temperature);
                        double condensed = (vapor - saturation) / (1.0 + gamma);
                        if (condensed < 0.0)
                        {
                            condensed = std::max(condensed, -cloud);
                        }
                        vapor -= condensed;
                        cloud += condensed;
                        theta += latent * condensed / (heatCapacity * base.Exner);
                    }

                    temperature = (base.PotentialTemperature + theta) * base.Exner;
                    const double activation = std::clamp((IceNucleationOnsetKelvin - temperature) /
                                                             (IceNucleationOnsetKelvin - HomogeneousFreezingKelvin),
                                                         0.0, 1.0);
                    if (temperature <= FreezingKelvin && (ice > 0.0 || activation > 0.0))
                    {
                        const double iceSaturation = SaturationSpecificHumidityOverIce(temperature, base.Pressure);
                        const double sublimationHeat = SubstanceDatabase::LatentHeatOfVaporization(temperature) + LatentHeatOfFusion();
                        const double feedback = sublimationHeat * sublimationHeat * iceSaturation /
                                                (heatCapacity * vaporGasConstant * temperature * temperature);
                        double relaxation = -std::expm1(-timeStep / IceDepositionTimescale);
                        if (temperature <= HomogeneousFreezingKelvin)
                        {
                            relaxation = 1.0;
                        }
                        else if (ice <= 0.0)
                        {
                            relaxation *= activation;
                        }
                        const double deposited = std::max(-ice, relaxation * (vapor - iceSaturation) / (1.0 + feedback));
                        vapor -= deposited;
                        ice += deposited;
                        theta += sublimationHeat * deposited / (heatCapacity * base.Exner);

                        const double aggregated = -std::expm1(-timeStep / IceToSnowTimescale) *
                                                  std::max(ice - IceToSnowThreshold, 0.0);
                        ice -= aggregated;
                        snow += aggregated;
                    }

                    // 未飽和の空気中での雨滴の蒸発（換気係数込み、KW78 式 (2.14)）。
                    if (rain > 0.0)
                    {
                        temperature = (base.PotentialTemperature + theta) * base.Exner;
                        latent = SubstanceDatabase::LatentHeatOfVaporization(temperature);
                        saturation = SubstanceDatabase::SaturationSpecificHumidity(temperature, base.Pressure);
                        gamma = latent * latent * saturation / (heatCapacity * vaporGasConstant * temperature * temperature);
                        const double rainDensity = 1.0e-3 * base.Density * rain; // g/cm³
                        const double ventilation =
                            (1.6 + 124.9 * std::pow(rainDensity, 0.2046)) * std::pow(rainDensity, 0.525);
                        double evaporated = timeStep * ventilation / (2.55e8 / (base.Pressure * saturation) + 5.4e5) *
                                            (saturation - vapor) / (1.0e-3 * base.Density * saturation);
                        evaporated = std::clamp(evaporated, 0.0, std::min(rain, std::max(0.0, (saturation - vapor) / (1.0 + gamma))));
                        rain -= evaporated;
                        vapor += evaporated;
                        theta -= latent * evaporated / (heatCapacity * base.Exner);
                    }

                    // 雪の昇華：雨滴の蒸発式を雪の量に当てはめた近似。昇華熱 L_s = L_v + L_f を使う。
                    if (snow > 0.0)
                    {
                        temperature = (base.PotentialTemperature + theta) * base.Exner;
                        const double sublimationHeat = SubstanceDatabase::LatentHeatOfVaporization(temperature) + LatentHeatOfFusion();
                        saturation = SaturationSpecificHumidityOverIce(temperature, base.Pressure);
                        gamma = sublimationHeat * sublimationHeat * saturation /
                                (heatCapacity * vaporGasConstant * temperature * temperature);
                        const double snowDensity = 1.0e-3 * base.Density * snow;
                        const double ventilation =
                            (1.6 + 124.9 * std::pow(snowDensity, 0.2046)) * std::pow(snowDensity, 0.525);
                        double sublimated = timeStep * ventilation / (2.55e8 / (base.Pressure * saturation) + 5.4e5) *
                                            (saturation - vapor) / (1.0e-3 * base.Density * saturation);
                        sublimated = std::clamp(sublimated, 0.0, std::min(snow, std::max(0.0, (saturation - vapor) / (1.0 + gamma))));
                        snow -= sublimated;
                        vapor += sublimated;
                        theta -= sublimationHeat * sublimated / (heatCapacity * base.Exner);
                    }

                    m_VaporMixing.At(x, y, z) = static_cast<float>(std::max(vapor, 0.0));
                    m_CloudWater.At(x, y, z) = static_cast<float>(cloud);
                    m_CloudIce.At(x, y, z) = static_cast<float>(ice);
                    m_RainWater.At(x, y, z) = static_cast<float>(rain);
                    m_Snow.At(x, y, z) = static_cast<float>(snow);
                    m_PotentialTemperature.At(x, y, z) = static_cast<float>(theta);
                }
            }
        });
    }

    void CloudSimulation::SedimentPrecipitation(double timeStep)
    {
        const double surfaceDensity = m_Base[0].Density;
        const size_t columns = static_cast<size_t>(m_SizeX) * m_SizeZ;
        std::vector<double> rainFallen(columns, 0.0); // 列ごとに地表へ落ちた量 [kg/m²]
        std::vector<double> snowFallen(columns, 0.0);
        // 1 本の鉛直列で、終端速度 fallSpeed の降水を風上差分で落とす。地表に落ちた量を返す。
        const auto sediment = [&](ScientificField& field, int x, int z, std::vector<double>& fallSpeed,
                                  std::vector<double>& flux) {
            double maximumSpeed = 0.0;
            for (double speed : fallSpeed)
            {
                maximumSpeed = std::max(maximumSpeed, speed);
            }
            if (maximumSpeed <= 0.0)
            {
                return 0.0;
            }
            // 風上差分の安定条件 V Δt / Δz ≤ 1 を満たすよう分割する。
            const int substeps = std::max(1, static_cast<int>(std::ceil(maximumSpeed * timeStep / (0.9 * m_CellMeters))));
            const double dt = timeStep / substeps;
            double fallen = 0.0;
            for (int substep = 0; substep < substeps; ++substep)
            {
                for (int y = 0; y < m_SizeY; ++y)
                {
                    // セル y の下面を通って落ちる質量フラックス [kg/(m²·s)]
                    flux[y] = m_Base[y].Density * field.At(x, y, z) * fallSpeed[y];
                }
                flux[m_SizeY] = 0.0;
                for (int y = 0; y < m_SizeY; ++y)
                {
                    float& value = field.At(x, y, z);
                    value = static_cast<float>(
                        std::max(0.0, value + dt * (flux[y + 1] - flux[y]) / (m_Base[y].Density * m_CellMeters)));
                }
                fallen += flux[0] * dt;
            }
            return fallen;
        };
        ParallelForSlices(m_SizeZ, [&](int z) {
            std::vector<double> fallSpeed(m_SizeY);
            std::vector<double> flux(m_SizeY + 1);
            for (int x = 0; x < m_SizeX; ++x)
            {
                const size_t column = static_cast<size_t>(z) * m_SizeX + x;
                for (int y = 0; y < m_SizeY; ++y)
                {
                    const double rain = m_RainWater.At(x, y, z);
                    // 雨の終端速度（KW78 式 (2.15)、密度補正つき）
                    fallSpeed[y] = rain > 0.0 ? 36.34 * std::pow(1.0e-3 * m_Base[y].Density * rain, 0.1364) *
                                                    std::sqrt(surfaceDensity / m_Base[y].Density)
                                              : 0.0;
                }
                rainFallen[column] = sediment(m_RainWater, x, z, fallSpeed, flux);
                for (int y = 0; y < m_SizeY; ++y)
                {
                    fallSpeed[y] = m_Snow.At(x, y, z) > 0.0f ? SnowFallSpeed * std::sqrt(surfaceDensity / m_Base[y].Density)
                                                             : 0.0;
                }
                snowFallen[column] = sediment(m_Snow, x, z, fallSpeed, flux);
            }
        });
        const double rainTotal = std::accumulate(rainFallen.begin(), rainFallen.end(), 0.0);
        const double snowTotal = std::accumulate(snowFallen.begin(), snowFallen.end(), 0.0);
        if (m_ClosedWaterCycle)
        {
            // 降水は地表へ戻る。雨は土壌へ、雪は積雪へ。土壌の容量を超えた分は表面流出として系の外へ出す。
            double runoff = 0.0;
            for (size_t column = 0; column < columns; ++column)
            {
                m_SoilWater[column] += rainFallen[column];
                m_Snowpack[column] += snowFallen[column];
                const double excess = std::max(m_SoilWater[column] - m_FieldCapacity, 0.0);
                m_SoilWater[column] -= excess;
                runoff += excess;
            }
            m_Water.AddOutflow(runoff * m_CellMeters * m_CellMeters);
        }
        else
        {
            m_Water.AddOutflow((rainTotal + snowTotal) * m_CellMeters * m_CellMeters);
        }
        m_Precipitation += rainTotal / columns;
        m_Snowfall += snowTotal / columns;
    }

    void CloudSimulation::ApplyBuoyancy(double timeStep)
    {
        const double gravity = Units::StandardGravity;
        const double virtualFactor = 1.0 / SubstanceDatabase::MolecularWeightRatio() - 1.0;
        // 浮力には全凝結物の荷重を含め、静水圧と釣り合う水平平均を除く。
        auto& buoyancy = m_Scratch;
        std::vector<double> levelMean(m_SizeY, 0.0);
        for (int y = 0; y < m_SizeY; ++y)
        {
            const BaseLevel& base = m_Base[y];
            double sum = 0.0;
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const double value =
                        gravity * (m_PotentialTemperature.At(x, y, z) / base.PotentialTemperature +
                                   virtualFactor * (m_VaporMixing.At(x, y, z) - base.SpecificHumidity) -
                                   m_CloudWater.At(x, y, z) - m_CloudIce.At(x, y, z) -
                                   m_RainWater.At(x, y, z) - m_Snow.At(x, y, z));
                    buoyancy.At(x, y, z) = static_cast<float>(value);
                    sum += value;
                }
            }
            levelMean[y] = sum / (m_SizeX * m_SizeZ);
        }
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 1; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const double face = 0.5 * (buoyancy.At(x, y - 1, z) - levelMean[y - 1] + buoyancy.At(x, y, z) - levelMean[y]);
                    m_VelocityY.At(x, y, z) += static_cast<float>(timeStep * face);
                }
            }
        }
    }

    void CloudSimulation::ApplyLargeScaleWind(double timeStep)
    {
        // 対流が運ぶ運動量で平均の風の鉛直分布は崩れていくが、実際の大気では大規模場（気圧傾度）がそれを保つ。
        // その効果を、各高さの水平平均の風だけを基本場の風へ緩和して表す。平均からのずれ（対流の擾乱）には触れない。
        const double relaxation = 1.0 - std::exp(-timeStep / LargeScaleWindTimescaleSeconds);
        const double cellsPerLevel = static_cast<double>(m_SizeX) * m_SizeZ;
        for (int y = 0; y < m_SizeY; ++y)
        {
            double meanX = 0.0;
            double meanZ = 0.0;
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    meanX += m_VelocityX.At(x, y, z);
                    meanZ += m_VelocityZ.At(x, y, z);
                }
            }
            const float shiftX = static_cast<float>((m_Base[y].WindX - meanX / cellsPerLevel) * relaxation);
            const float shiftZ = static_cast<float>((m_Base[y].WindZ - meanZ / cellsPerLevel) * relaxation);
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    m_VelocityX.At(x, y, z) += shiftX;
                    m_VelocityZ.At(x, y, z) += shiftZ;
                }
            }
        }
    }

    void CloudSimulation::ApplySponge(double timeStep)
    {
        // 上端付近で速度の擾乱（基本場の風からのずれ）を減衰させ、温位偏差を水平平均へ戻す（重力波の反射を防ぐ）。
        const auto strength = [&](double heightFraction) {
            if (heightFraction <= SpongeStartFraction)
            {
                return 1.0;
            }
            const double depth = (heightFraction - SpongeStartFraction) / (1.0 - SpongeStartFraction);
            return std::exp(-depth * depth * timeStep / SpongeTimescaleSeconds);
        };
        for (int y = 0; y <= m_SizeY; ++y)
        {
            const float faceFactor = static_cast<float>(strength(static_cast<double>(y) / m_SizeY));
            const float cellFactor = static_cast<float>(strength((y + 0.5) / m_SizeY));
            if (faceFactor >= 1.0f && cellFactor >= 1.0f)
            {
                continue;
            }
            double meanTheta = 0.0;
            if (y < m_SizeY)
            {
                for (int z = 0; z < m_SizeZ; ++z)
                {
                    for (int x = 0; x < m_SizeX; ++x)
                    {
                        meanTheta += m_PotentialTemperature.At(x, y, z);
                    }
                }
                meanTheta /= m_SizeX * m_SizeZ;
            }
            for (int z = 0; z < m_SizeZ; ++z)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    m_VelocityY.At(x, y, z) *= faceFactor;
                    if (y < m_SizeY)
                    {
                        const float baseX = static_cast<float>(m_Base[y].WindX);
                        const float baseZ = static_cast<float>(m_Base[y].WindZ);
                        float& u = m_VelocityX.At(x, y, z);
                        float& w = m_VelocityZ.At(x, y, z);
                        u = baseX + (u - baseX) * cellFactor;
                        w = baseZ + (w - baseZ) * cellFactor;
                        float& theta = m_PotentialTemperature.At(x, y, z);
                        theta = static_cast<float>(meanTheta + (theta - meanTheta) * cellFactor);
                    }
                }
            }
        }
    }

    void CloudSimulation::Project()
    {
        // ∇·(ρ₀∇φ) = ∇·(ρ₀u)。各セルの式を ρ₀ で割って赤黒 SOR で解く。
        // 面密度は隣接セルで共有し、閉じた上下境界の流束はゼロ。
        const double h = m_CellMeters;
        auto& divergence = m_Scratch;
        const auto computeDivergence = [&](int z) {
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const int nextX = ScientificField::Wrap(x + 1, m_SizeX);
                    const int nextZ = ScientificField::Wrap(z + 1, m_SizeZ);
                    divergence.At(x, y, z) = static_cast<float>(
                        (m_VelocityX.At(nextX, y, z) - m_VelocityX.At(x, y, z) +
                         m_UpperFaceDensityRatio[y] * m_VelocityY.At(x, y + 1, z) -
                         m_LowerFaceDensityRatio[y] * m_VelocityY.At(x, y, z) +
                         m_VelocityZ.At(x, y, nextZ) - m_VelocityZ.At(x, y, z)) /
                        h);
                }
            }
        };
        ParallelForSlices(m_SizeZ, computeDivergence);

        const float relaxation = static_cast<float>(OverRelaxation);
        const float hSquared = static_cast<float>(h * h);
        for (int iteration = 0; iteration < PressureIterations; ++iteration)
        {
            for (int color = 0; color < 2; ++color)
            {
                ParallelForSlices(m_SizeZ, [&](int z) {
                    const int previousZ = ScientificField::Wrap(z - 1, m_SizeZ);
                    const int nextZ = ScientificField::Wrap(z + 1, m_SizeZ);
                    for (int y = 0; y < m_SizeY; ++y)
                    {
                        for (int x = (y + z + color) & 1; x < m_SizeX; x += 2)
                        {
                            const int previousX = ScientificField::Wrap(x - 1, m_SizeX);
                            const int nextX = ScientificField::Wrap(x + 1, m_SizeX);
                            float sum = m_Pressure.At(previousX, y, z) + m_Pressure.At(nextX, y, z) +
                                        m_Pressure.At(x, y, previousZ) + m_Pressure.At(x, y, nextZ);
                            float neighbors = 4.0f;
                            if (y > 0)
                            {
                                sum += m_LowerFaceDensityRatio[y] * m_Pressure.At(x, y - 1, z);
                                neighbors += m_LowerFaceDensityRatio[y];
                            }
                            if (y < m_SizeY - 1)
                            {
                                sum += m_UpperFaceDensityRatio[y] * m_Pressure.At(x, y + 1, z);
                                neighbors += m_UpperFaceDensityRatio[y];
                            }
                            float& value = m_Pressure.At(x, y, z);
                            const float solved = (sum - hSquared * divergence.At(x, y, z)) / neighbors;
                            value += relaxation * (solved - value);
                        }
                    }
                });
            }
        }

        const float inverseH = static_cast<float>(1.0 / h);
        ParallelForSlices(m_SizeZ, [&](int z) {
            const int previousZ = ScientificField::Wrap(z - 1, m_SizeZ);
            for (int y = 0; y < m_SizeY; ++y)
            {
                for (int x = 0; x < m_SizeX; ++x)
                {
                    const int previousX = ScientificField::Wrap(x - 1, m_SizeX);
                    const float center = m_Pressure.At(x, y, z);
                    m_VelocityX.At(x, y, z) -= (center - m_Pressure.At(previousX, y, z)) * inverseH;
                    m_VelocityZ.At(x, y, z) -= (center - m_Pressure.At(x, y, previousZ)) * inverseH;
                    if (y > 0)
                    {
                        m_VelocityY.At(x, y, z) -= (center - m_Pressure.At(x, y - 1, z)) * inverseH;
                    }
                }
            }
        });

        ParallelForSlices(m_SizeZ, computeDivergence);
        double squared = 0.0;
        for (float value : divergence.Values())
        {
            squared += static_cast<double>(value) * value;
        }
        m_LastDivergence = std::sqrt(squared / divergence.Values().size());
    }

    double CloudSimulation::TotalWaterKilograms() const
    {
        const double cellVolume = m_CellMeters * m_CellMeters * m_CellMeters;
        double total = 0.0;
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int y = 0; y < m_SizeY; ++y)
            {
                double row = 0.0;
                for (int x = 0; x < m_SizeX; ++x)
                {
                    row += m_VaporMixing.At(x, y, z) + m_CloudWater.At(x, y, z) + m_RainWater.At(x, y, z) +
                        m_CloudIce.At(x, y, z) + m_Snow.At(x, y, z);
                }
                total += row * m_Base[y].Density * cellVolume;
            }
        }
        if (m_ClosedWaterCycle)
        {
            // 地表の水と積雪も同じ閉じた系の一部
            const double cellArea = m_CellMeters * m_CellMeters;
            for (size_t column = 0; column < m_SoilWater.size(); ++column)
            {
                total += (m_SoilWater[column] + m_Snowpack[column]) * cellArea;
            }
        }
        return total;
    }

    void CloudSimulation::Publish(const AtmosphereSettings& atmosphere)
    {
        const double waterDensity = SubstanceDatabase::Get(SubstanceId::LiquidWater).DensityKilogramsPerCubicMeter;
        const double dropletNumber =
            Units::PerCubicCentimeterToPerCubicMeter(atmosphere.CloudDropletNumberPerCubicCentimeter);
        auto snapshot = std::make_shared<CloudFieldSnapshot>();
        snapshot->SizeX = m_SizeX;
        snapshot->SizeY = m_SizeY;
        snapshot->SizeZ = m_SizeZ;
        snapshot->DomainWidthMeters = m_SizeX * m_CellMeters;
        snapshot->DomainHeightMeters = m_SizeY * m_CellMeters;
        snapshot->SimulatedSeconds = m_Time;
        snapshot->ExtinctionHalf.resize(static_cast<size_t>(m_SizeX) * m_SizeY * m_SizeZ);
        const size_t sectionSize = static_cast<size_t>(m_SizeX) * m_SizeY;
        snapshot->Rain = {"雨水の鉛直断面", "g/kg", m_SizeX, m_SizeY, std::vector<float>(sectionSize)};
        snapshot->Snow = {"降雪の鉛直断面", "g/kg", m_SizeX, m_SizeY, std::vector<float>(sectionSize)};
        const size_t surfaceSize = static_cast<size_t>(m_SizeX) * m_SizeZ;
        snapshot->Fog = {"地表の視程", "m", m_SizeX, m_SizeZ, std::vector<float>(surfaceSize), 0.0f, 1000.0f};
        if (m_ClosedWaterCycle)
        {
            snapshot->Soil = {"土壌の水", "mm", m_SizeX, m_SizeZ, std::vector<float>(surfaceSize)};
            snapshot->Snowpack = {"積雪（水換算）", "mm", m_SizeX, m_SizeZ, std::vector<float>(surfaceSize)};
            const auto toFloat = [](double value) { return static_cast<float>(value); };
            std::transform(m_SoilWater.begin(), m_SoilWater.end(), snapshot->Soil.Values.begin(), toFloat);
            std::transform(m_Snowpack.begin(), m_Snowpack.end(), snapshot->Snowpack.Values.begin(), toFloat);
        }

        int lowestCloud = m_SizeY;
        int highestCloud = -1;
        double weightedDiameter = 0.0;
        double cloudWaterMass = 0.0;
        double maximumCloud = 0.0;
        double maximumIce = 0.0;
        double maximumRain = 0.0;
        double maximumSnow = 0.0;
        double minimumVisibility = std::numeric_limits<double>::infinity();
        int foggyColumns = 0;
        double liquidWaterPath = 0.0;
        double iceWaterPath = 0.0;
        int cloudyColumns = 0;
        for (int z = 0; z < m_SizeZ; ++z)
        {
            for (int x = 0; x < m_SizeX; ++x)
            {
                bool cloudyColumn = false;
                for (int y = 0; y < m_SizeY; ++y)
                {
                    const double density = m_Base[y].Density;
                    const double cloud = std::max(0.0f, m_CloudWater.At(x, y, z));
                    const double ice = std::max(0.0f, m_CloudIce.At(x, y, z));
                    const double rain = std::max(0.0f, m_RainWater.At(x, y, z));
                    const double snow = std::max(0.0f, m_Snow.At(x, y, z));
                    if (z == m_SizeZ / 2)
                    {
                        const size_t pixel = static_cast<size_t>(m_SizeY - 1 - y) * m_SizeX + x;
                        snapshot->Rain.Values[pixel] = static_cast<float>(rain * 1000.0);
                        snapshot->Snow.Values[pixel] = static_cast<float>(snow * 1000.0);
                    }
                    double extinction = 0.0;
                    // 幾何光学近似（消散効率 Q_ext ≈ 2）：σ = 3 LWC / (2 ρ_w r_e)
                    if (cloud > 0.0)
                    {
                        const double liquidWater = density * cloud; // kg/m³
                        const double volumeRadius =
                            std::cbrt(3.0 * liquidWater / (4.0 * Units::Pi * waterDensity * dropletNumber));
                        const double effectiveRadius = volumeRadius / std::cbrt(DropletSpectralRatio);
                        extinction += 3.0 * liquidWater / (2.0 * waterDensity * effectiveRadius);
                        if (cloud > CloudWaterThreshold)
                        {
                            weightedDiameter += 2.0e6 * effectiveRadius * liquidWater;
                            cloudWaterMass += liquidWater;
                        }
                        liquidWaterPath += liquidWater * m_CellMeters;
                    }
                    if (ice > 0.0)
                    {
                        const double iceWater = density * ice;
                        extinction += 3.0 * iceWater / (2.0 * IceDensity * IceEffectiveRadiusMeters);
                        iceWaterPath += iceWater * m_CellMeters;
                        if (ice > CloudWaterThreshold)
                        {
                            weightedDiameter += 2.0e6 * IceEffectiveRadiusMeters * iceWater;
                            cloudWaterMass += iceWater;
                        }
                    }
                    if (cloud + ice > CloudWaterThreshold)
                    {
                        lowestCloud = std::min(lowestCloud, y);
                        highestCloud = std::max(highestCloud, y);
                        cloudyColumn = true;
                    }
                    if (rain > 0.0)
                    {
                        // Marshall–Palmer 分布 n(D) = N₀ e^{−λD} の有効半径は 1.5/λ。
                        const double rainWater = density * rain;
                        const double slope = std::pow(Units::Pi * waterDensity * MarshallPalmerIntercept / rainWater, 0.25);
                        extinction += 3.0 * rainWater / (2.0 * waterDensity * (1.5 / slope));
                    }
                    if (snow > 0.0)
                    {
                        // 指数分布の雪片（Lin et al. 1983）。幾何光学で σ = π N₀ / λ³。
                        const double snowWater = density * snow;
                        const double slope = std::pow(Units::Pi * SnowBulkDensity * SnowIntercept / snowWater, 0.25);
                        extinction += Units::Pi * SnowIntercept / (slope * slope * slope);
                    }
                    if (y == 0)
                    {
                        const double visibility = extinction > 0.0 ? KoschmiederConstant / extinction
                                                                   : std::numeric_limits<double>::infinity();
                        minimumVisibility = std::min(minimumVisibility, visibility);
                        foggyColumns += visibility < FogVisibilityMeters ? 1 : 0;
                        snapshot->Fog.Values[static_cast<size_t>(z) * m_SizeX + x] =
                            static_cast<float>(std::min(visibility, FogVisibilityMeters));
                    }
                    maximumSnow = std::max(maximumSnow, snow);
                    maximumCloud = std::max(maximumCloud, cloud);
                    maximumIce = std::max(maximumIce, ice);
                    maximumRain = std::max(maximumRain, rain);
                    snapshot->ExtinctionHalf[(static_cast<size_t>(z) * m_SizeY + y) * m_SizeX + x] =
                        FloatToHalf(static_cast<float>(extinction));
                }
                cloudyColumns += cloudyColumn ? 1 : 0;
            }
        }
        if (highestCloud >= lowestCloud)
        {
            snapshot->CloudBottomMeters = lowestCloud * m_CellMeters;
            snapshot->CloudTopMeters = (highestCloud + 1) * m_CellMeters;
        }
        snapshot->EffectiveDiameterMicrometers =
            cloudWaterMass > 0.0 ? weightedDiameter / cloudWaterMass : snapshot->EffectiveDiameterMicrometers;

        double maximumUpdraft = 0.0;
        for (float value : m_VelocityY.Values())
        {
            maximumUpdraft = std::max(maximumUpdraft, static_cast<double>(value));
        }
        m_Water.Measure(TotalWaterKilograms());

        std::lock_guard lock(m_PublishMutex);
        snapshot->Version = ++m_Version;
        m_Snapshot = snapshot;
        CloudDiagnostics& diagnostics = m_Diagnostics;
        diagnostics.SimulatedSeconds = m_Time;
        diagnostics.StepMilliseconds = m_LastStepMilliseconds;
        diagnostics.TimeStepSeconds = m_LastTimeStep;
        diagnostics.MaxUpdraftMetersPerSecond = maximumUpdraft;
        diagnostics.MaxCloudWaterGramsPerKilogram = maximumCloud * 1000.0;
        diagnostics.MaxCloudIceGramsPerKilogram = maximumIce * 1000.0;
        diagnostics.MaxRainWaterGramsPerKilogram = maximumRain * 1000.0;
        diagnostics.CloudCoverFraction = static_cast<double>(cloudyColumns) / (m_SizeX * m_SizeZ);
        diagnostics.LiquidWaterPathGramsPerSquareMeter = liquidWaterPath * 1000.0 / (m_SizeX * m_SizeZ);
        diagnostics.IceWaterPathGramsPerSquareMeter = iceWaterPath * 1000.0 / (m_SizeX * m_SizeZ);
        diagnostics.AccumulatedPrecipitationMillimeters = m_Precipitation; // 1 kg/m² = 1 mm
        diagnostics.AccumulatedSnowfallMillimeters = m_Snowfall;
        diagnostics.MaxSnowGramsPerKilogram = maximumSnow * 1000.0;
        const double columns = static_cast<double>(m_SizeX) * m_SizeZ;
        diagnostics.SoilWaterMillimeters =
            m_ClosedWaterCycle ? std::accumulate(m_SoilWater.begin(), m_SoilWater.end(), 0.0) / columns : 0.0;
        diagnostics.SnowpackMillimeters =
            m_ClosedWaterCycle ? std::accumulate(m_Snowpack.begin(), m_Snowpack.end(), 0.0) / columns : 0.0;
        diagnostics.SurfaceVisibilityMeters = minimumVisibility;
        diagnostics.FogFraction = foggyColumns / columns;
        diagnostics.DivergenceResidualPerSecond = m_LastDivergence;
        diagnostics.CloudBottomMeters = snapshot->CloudBottomMeters;
        diagnostics.CloudTopMeters = snapshot->CloudTopMeters;
        diagnostics.EffectiveDiameterMicrometers = cloudWaterMass > 0.0 ? snapshot->EffectiveDiameterMicrometers : 0.0;
        diagnostics.Water = m_Water;
    }
}
