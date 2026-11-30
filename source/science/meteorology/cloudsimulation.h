#pragma once

#include "atmospherestate.h"
#include "science/core/conservationvalidator.h"
#include "science/core/fieldslice.h"
#include "science/core/scientificfield.h"
#include "science/core/simulationscheduler.h"

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <mutex>
#include <random>
#include <vector>

namespace Science
{
    // 雲解像モデルの数値設定。大気の状態（AtmosphereSettings）とは分け、計算領域と解像度だけを持つ。
    struct CloudModelSettings
    {
        bool Enabled = false;
        // x, z とも同じ幅（水平方向は周期境界）。格子は立方体セルで、高さは常に幅の 3/4 になる。
        float DomainWidthMeters = 6400.0f;
        // 水平方向のセル数（16 の倍数）。鉛直は 3/4。計算量はおおむねセル数の 3 乗に比例する。
        int HorizontalCells = 64;
        float SurfaceHeterogeneity = 0.5f;  // 地表フラックスの空間変動の相対振幅（土地利用の不均一さ）
        float SpinUpMinutes = 20.0f;        // リセット直後に先に進める時間
        uint32_t Seed = 1;
        // 閉じた水循環：地表の水（土壌水分のバケツ）と積雪を持ち、蒸発はそこから取り、降水はそこへ戻す。
        // false なら地表は無限の水源で、潜熱フラックスの設定値どおりに蒸発し、降水は領域外へ出ていく。
        bool ClosedWaterCycle = false;
        float InitialSoilWaterMillimeters = 100.0f;
        float FieldCapacityMillimeters = 150.0f; // バケツの容量（Manabe 1969）

        static constexpr int MinHorizontalCells = 32;
        static constexpr int MaxHorizontalCells = 128;

        int VerticalCells() const
        {
            return HorizontalCells * 3 / 4;
        }
        double CellMeters() const
        {
            return DomainWidthMeters / HorizontalCells;
        }
        double DomainHeightMeters() const
        {
            return CellMeters() * VerticalCells();
        }

        void Validate();
    };

    // 描画側へ渡す読み取り専用の状態。値は SI 単位。
    struct CloudFieldSnapshot
    {
        int SizeX = 0;
        int SizeY = 0;
        int SizeZ = 0;
        // 体積消散係数 σ_ext [1/m] の半精度浮動小数。x が最も速く、次に y（鉛直）、z の順。
        std::vector<uint16_t> ExtinctionHalf;
        FieldSlice Rain;
        FieldSlice Snow;
        FieldSlice Fog;
        FieldSlice Soil;
        FieldSlice Snowpack;
        double DomainWidthMeters = 0.0;
        double DomainHeightMeters = 0.0;
        // 雲の存在する高さ（地表からの m）。雲がなければ Top < Bottom。
        double CloudBottomMeters = 0.0;
        double CloudTopMeters = -1.0;
        // 雲水と雲氷の質量で重み付けした有効直径 [µm]。位相関数の計算に使う。
        double EffectiveDiameterMicrometers = 20.0;
        double SimulatedSeconds = 0.0;
        uint64_t Version = 0;
    };

    struct CloudDiagnostics
    {
        double SimulatedSeconds = 0.0;
        double PendingSeconds = 0.0;      // 計算が追いつかず未処理の物理時間
        double DroppedSeconds = 0.0;      // 上限を超えて捨てた物理時間
        double LastJobMilliseconds = 0.0;
        double StepMilliseconds = 0.0;
        double TimeStepSeconds = 0.0;
        double MaxUpdraftMetersPerSecond = 0.0;
        double MaxCloudWaterGramsPerKilogram = 0.0;
        double MaxCloudIceGramsPerKilogram = 0.0;
        double MaxRainWaterGramsPerKilogram = 0.0;
        double MaxSnowGramsPerKilogram = 0.0;
        double CloudCoverFraction = 0.0;
        double LiquidWaterPathGramsPerSquareMeter = 0.0; // 領域平均
        double IceWaterPathGramsPerSquareMeter = 0.0;    // 領域平均（雲氷）
        double AccumulatedPrecipitationMillimeters = 0.0; // 雨（領域平均）
        double AccumulatedSnowfallMillimeters = 0.0;      // 雪（水換算、領域平均）
        double SoilWaterMillimeters = 0.0;                // 閉じた水循環のときの地表の水（領域平均）
        double SnowpackMillimeters = 0.0;                 // 積雪（水換算、領域平均）
        double SurfaceVisibilityMeters = 0.0;             // 最下層の最小視程（Koschmieder）
        double FogFraction = 0.0;                         // 最下層の視程が 1 km 未満の地点の割合（WMO の霧）
        double DivergenceResidualPerSecond = 0.0;        // 射影後の ∇·(ρ₀u)/ρ₀ の RMS
        double CloudBottomMeters = 0.0;
        double CloudTopMeters = -1.0;
        double EffectiveDiameterMicrometers = 0.0;
        ConservationValidator Water{"全水量", "kg"};
        bool SpinningUp = false;
    };

    // 混合相のバルク微物理を用いる 3 次元雲解像モデル。
    //  ・力学：MAC 格子、セミラグランジュ移流、浮力、基本場の密度を重みとする圧力射影
    //  ・熱力学：温位と比湿を移流し、飽和調節で凝結・蒸発させ潜熱を戻す
    //  ・微物理：自動変換・併合・雨の蒸発・落下（Kessler 1969, Klemp & Wilhelmson 1978）
    //  ・境界：水平は周期境界、上下面は滑り壁、上部 25 % に波を吸収するスポンジ層
    //  ・一般風の鉛直シア：水平平均の風を基本場の風へ緩和する（大規模場による強制）
    // 計算は別スレッドで行い、描画スレッドは CloudFieldSnapshot だけを読む。
    class CloudSimulation : public SimulationSystem
    {
    public:
        CloudSimulation(const AtmosphereSettings& atmosphere, const CloudModelSettings& model);
        ~CloudSimulation() override;

        std::string_view Name() const override
        {
            return "雲の力学と微物理";
        }
        // 実時間での更新目標。物理時間の積分刻みは StableTimeStep で決める。
        double UpdateRateHz() const override
        {
            return 24.0;
        }
        void Advance(double simulatedSeconds) override;

        void RequestReset();
        void WaitForIdle();
        // 描画側は Version が変わったときだけ再アップロードする。
        std::shared_ptr<const CloudFieldSnapshot> Snapshot() const;
        CloudDiagnostics Diagnostics() const;

    private:
        struct BaseLevel
        {
            double Temperature;
            double Pressure;
            double Density;
            double PotentialTemperature;
            double Exner;
            double SpecificHumidity;
            // 一般風（地表の風）と一緒に動く座標系から見た、この高さの水平風 [m/s]（風の鉛直シア）。
            double WindX;
            double WindZ;
        };

        struct JobInput
        {
            AtmosphereSettings Atmosphere;
            CloudModelSettings Model;
            double SimulatedSeconds;
            bool Reset;
        };

        void RunJob(JobInput input);
        void Initialize(const JobInput& input);
        void Step(double timeStep, const AtmosphereSettings& atmosphere);
        double StableTimeStep(double maxTimeStep) const;

        void Advect(double timeStep);
        void ApplyTurbulentMixing(double timeStep);
        void ApplySurfaceAndRadiation(double timeStep, const AtmosphereSettings& atmosphere);
        void ApplyMicrophysics(double timeStep);
        void SedimentPrecipitation(double timeStep);
        void ApplyBuoyancy(double timeStep);
        void SetBaseWind(const AtmosphereSettings& atmosphere);
        void ApplyLargeScaleWind(double timeStep);
        void ApplySponge(double timeStep);
        void Project();

        double TotalWaterKilograms() const;
        void Publish(const AtmosphereSettings& atmosphere);
        void SampleVelocity(float x, float y, float z, float& u, float& v, float& w) const;

        static bool BaseStateChanged(const JobInput& previous, const JobInput& next);

        const AtmosphereSettings& m_AtmosphereSource;
        const CloudModelSettings& m_ModelSource;

        // ---- 計算スレッドだけが触る状態
        void ResizeGrid(int sizeX, int sizeY, int sizeZ);

        int m_SizeX = 0;
        int m_SizeY = 0;
        int m_SizeZ = 0;
        double m_CellMeters = 100.0;
        std::vector<BaseLevel> m_Base;
        std::vector<float> m_UpperFaceDensityRatio;
        std::vector<float> m_LowerFaceDensityRatio;
        ScientificField m_VelocityX, m_VelocityY, m_VelocityZ;
        ScientificField m_PotentialTemperature; // 基本場からの偏差 θ' [K]
        ScientificField m_VaporMixing;          // 比湿 q_v [kg/kg]
        ScientificField m_CloudWater;           // 雲水 q_c [kg/kg]
        ScientificField m_CloudIce;             // 雲氷 q_i [kg/kg]
        ScientificField m_RainWater;            // 雨水 q_r [kg/kg]
        ScientificField m_Snow;                 // 雪 q_s [kg/kg]
        ScientificField m_Pressure;             // 射影のポテンシャル（前回値を初期値に使う）
        ScientificField m_Scratch;
        std::vector<float> m_SurfacePattern;    // 地表フラックスの空間分布（平均 1）
        std::mt19937 m_Random;
        double m_Time = 0.0;
        double m_Precipitation = 0.0; // kg/m²
        double m_Snowfall = 0.0;      // kg/m²（水換算）
        bool m_ClosedWaterCycle = false;
        double m_FieldCapacity = 150.0;    // kg/m²
        std::vector<double> m_SoilWater;   // 列ごとの地表の水 [kg/m²]
        std::vector<double> m_Snowpack;    // 列ごとの積雪 [kg/m²]
        double m_LastDivergence = 0.0;
        double m_LastTimeStep = 0.0;
        double m_LastStepMilliseconds = 0.0;
        ConservationValidator m_Water{"全水量", "kg"};
        bool m_Initialized = false;

        // ---- スレッド間で共有する状態
        std::future<void> m_Job;
        std::atomic<bool> m_ResetRequested{true};
        double m_PendingSeconds = 0.0; // 主スレッドのみ
        double m_DroppedSeconds = 0.0; // 主スレッドのみ
        JobInput m_LastLaunched{};     // 主スレッドのみ。基本場の変更検出に使う
        bool m_HasLaunched = false;    // 主スレッドのみ
        double m_JobLeftoverSeconds = 0.0; // 計算スレッドが書き、Job の完了後に主スレッドが読む
        mutable std::mutex m_PublishMutex;
        std::shared_ptr<const CloudFieldSnapshot> m_Snapshot;
        CloudDiagnostics m_Diagnostics;
        uint64_t m_Version = 0;
    };
}
