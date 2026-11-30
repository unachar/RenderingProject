#pragma once

#include "science/core/conservationvalidator.h"
#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"
#include "science/matter/scientificmaterial.h"

#include <array>
#include <cstdint>
#include <vector>

namespace Science
{
    // 計算領域の外側の面の扱い。
    enum class HeatBoundary
    {
        Adiabatic, // 熱を通さない（対称面・断熱材）
        Exposed,   // 周囲の空気に触れる（対流・放射・蒸発）
        Fixed      // 温度を固定（解析解との比較用）
    };

    // 物体の周囲の条件。ワールド共通の大気（AtmosphereSettings）から作る。
    struct HeatEnvironment
    {
        double AmbientKelvin = 293.15;
        double RelativeHumidity = 0.5;           // 0〜1
        double ConvectionCoefficient = 10.0;     // W/(m²·K)。自然対流は 2〜25 程度（Incropera Table 1.1）
        double SolarIrradiance = 0.0;            // 上向きの面が受ける日射 [W/m²]
        bool Radiation = true;
        bool Evaporation = true;
    };

    // 立方体セルの 3 次元格子でエンタルピー法により熱伝導と相変化を解く。
    //  ・熱伝導：有限体積法。面の熱コンダクタンスは両セルの熱抵抗の直列（調和平均）
    //  ・融解・凝固：エンタルピーから温度と液相率を求める（Voller & Prakash 1987 の考え方）
    //  ・表面：対流 h(T∞−T)、灰色体の放射 εσ(T∞⁴−T⁴)、日射の吸収（吸収率 = 放射率）
    //  ・蒸発・凝結：Lewis の関係から物質伝達係数を求め、表面と周囲の水蒸気密度差で水を出し入れする
    // 時間積分は陽解法で、刻み幅はセルごとの熱容量 / 熱コンダクタンスの和から決める（無条件ではない）。
    // 液体の水の対流（自然対流）は扱わず、伝導だけで近似する。
    class HeatGrid
    {
    public:
        static constexpr int8_t Empty = -1;

        HeatGrid() = default;
        HeatGrid(int sizeX, int sizeY, int sizeZ, double cellMeters);

        void SetCell(int x, int y, int z, MaterialId material, double temperatureKelvin);
        void SetHeater(int x, int y, int z, double watts);
        // face：0 −x, 1 +x, 2 −y, 3 +y, 4 −z, 5 +z
        void SetBoundary(int face, HeatBoundary boundary, double fixedKelvin = 0.0);
        // 開始時の総エネルギー・総水量を記録する。セルを設定し終えてから呼ぶ。
        void BeginValidation();

        // seconds だけ進める。刻みが maxSteps を超える分は進めず、戻り値で進めた時間を返す。
        double Advance(double seconds, const HeatEnvironment& environment, int maxSteps);
        double StableTimeStep(const HeatEnvironment& environment) const;

        int SizeX() const
        {
            return m_SizeX;
        }
        int SizeY() const
        {
            return m_SizeY;
        }
        int SizeZ() const
        {
            return m_SizeZ;
        }
        double CellMeters() const
        {
            return m_Cell;
        }
        bool IsMaterial(int x, int y, int z) const
        {
            return m_Material[Index(x, y, z)] != Empty;
        }
        double Temperature(int x, int y, int z) const
        {
            return m_Temperature[Index(x, y, z)];
        }
        double LiquidFraction(int x, int y, int z) const
        {
            return m_Liquid[Index(x, y, z)];
        }
        double DewKilograms(int x, int y, int z) const
        {
            return m_Film[Index(x, y, z)];
        }
        double TotalEnergy() const;
        double TotalWater() const;
        double SimulatedSeconds() const
        {
            return m_Time;
        }
        const ConservationValidator& Energy() const
        {
            return m_Energy;
        }
        const ConservationValidator& Water() const
        {
            return m_Water;
        }
        double EvaporatedKilograms() const
        {
            return m_Evaporated;
        }
        double CondensedKilograms() const
        {
            return m_Condensed;
        }

        // z = sliceZ の鉛直断面（x 横、y 縦）。物質のないセルは NaN。
        FieldSlice TemperatureSlice(int sliceZ) const;
        FieldSlice LiquidSlice(int sliceZ) const;
        FieldSlice MoistureSlice(int sliceZ, bool condensation) const;

    private:
        size_t Index(int x, int y, int z) const
        {
            return (static_cast<size_t>(z) * m_SizeY + y) * m_SizeX + x;
        }
        const ScientificMaterial& MaterialOf(size_t index) const
        {
            return MaterialDatabase::Get(static_cast<MaterialId>(m_Material[index]));
        }
        double CellVolume() const
        {
            return m_Cell * m_Cell * m_Cell;
        }
        // 水のセルは蒸発で体積（量）が減る。残っている割合を掛けた体積。
        double MaterialVolume(size_t index) const
        {
            return CellVolume() * m_Amount[index];
        }
        // 周囲の空気について、1 刻みの間は変わらない値
        struct SurfaceAir
        {
            double VaporDensity = 0.0; // 周囲の水蒸気密度 [kg/m³]
            double MassTransfer = 0.0; // 物質伝達係数 [m/s]
        };
        static SurfaceAir MakeSurfaceAir(const HeatEnvironment& environment);

        // エンタルピーから温度・液相率・熱伝導率を求め直す。
        void UpdateTemperatures();
        // 1 刻み進める。終わりに UpdateTemperatures を呼び、温度を新しいエンタルピーにそろえる。
        void Step(double timeStep, const HeatEnvironment& environment);
        void ExposedFace(size_t index, bool facesUp, double timeStep, const HeatEnvironment& environment,
                         const SurfaceAir& air, std::vector<double>& delta);

        int m_SizeX = 0;
        int m_SizeY = 0;
        int m_SizeZ = 0;
        double m_Cell = 1.0;
        std::vector<int8_t> m_Material;
        std::vector<double> m_Enthalpy;    // セルの全エンタルピー [J]
        std::vector<double> m_Amount;      // 物質の残っている割合（水の蒸発用、他は 1）
        std::vector<double> m_Film;        // 表面に凝結した水（露）[kg]
        std::vector<double> m_Heater;      // 発熱 [W]
        std::vector<double> m_Temperature; // [K]（m_Enthalpy から求めた値）
        std::vector<double> m_Liquid;      // 液相率
        std::vector<double> m_Conductivity; // 熱伝導率 [W/(m·K)]（m_Liquid から求めた値）
        std::vector<double> m_EnergyDelta; // 刻みごとの熱収支に再利用する。
        std::array<HeatBoundary, 6> m_Boundary{HeatBoundary::Exposed, HeatBoundary::Exposed, HeatBoundary::Adiabatic,
                                               HeatBoundary::Exposed, HeatBoundary::Exposed, HeatBoundary::Exposed};
        std::array<double, 6> m_FixedKelvin{};
        double m_Time = 0.0;
        double m_Evaporated = 0.0;
        double m_Condensed = 0.0;
        ConservationValidator m_Energy{"全エネルギー", "J"};
        ConservationValidator m_Water{"水の質量", "kg"};
    };

    // 解析解との比較：
    //  1. 対流境界の半無限固体（Incropera Eq. 5.60）
    //  2. 1 相 Stefan 問題（Neumann の相似解、Carslaw & Jaeger §11.2）
    //  3. 集中熱容量の放射冷却（Incropera Eq. 5.18）
    //  4. 発熱・蒸発を含む 3 次元のエネルギー・水の収支
    ValidationReport RunHeatValidation();
}
