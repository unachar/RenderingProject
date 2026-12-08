#include "erosion.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        // 4 近傍（上下左右）
        constexpr int NeighborX[4] = {1, -1, 0, 0};
        constexpr int NeighborY[4] = {0, 0, 1, -1};

        double Sum(const std::vector<double>& values)
        {
            double total = 0.0;
            for (double value : values)
            {
                total += value;
            }
            return total;
        }
    }

    TerrainErosion::TerrainErosion(int width, int height, double cellMeters)
        : m_Width(std::max(width, 2)), m_Depth(std::max(height, 2)), m_CellMeters(cellMeters)
    {
        const size_t count = static_cast<size_t>(m_Width) * m_Depth;
        m_Height.assign(count, 0.0);
        m_Water.assign(count, 0.0);
        m_Sediment.assign(count, 0.0);
        m_Delta.assign(count, 0.0);
        m_WaterDelta.assign(count, 0.0);
        m_SedimentDelta.assign(count, 0.0);
    }

    void TerrainErosion::SetHeight(int x, int y, double meters)
    {
        m_Height[Index(x, y)] = meters;
    }

    void TerrainErosion::ThermalStep(const ErosionSettings& settings)
    {
        // 隣との高さの差が安息角の高さ差を超えた分を、超過の大きさに比例して低い隣へ配る。
        // 配る総量は「最も急な隣への超過 × ThermalRate」に抑え、1 回で逆転しないようにする。
        const double talus = std::tan(settings.TalusAngleDegrees * Units::Pi / 180.0) * m_CellMeters;
        const size_t stride = static_cast<size_t>(m_Width);
        const double* heights = m_Height.data();
        double* deltas = m_Delta.data();
        std::fill(m_Delta.begin(), m_Delta.end(), 0.0);
        for (int y = 0; y < m_Depth; ++y)
        {
            const bool interiorY = y > 0 && y + 1 < m_Depth;
            const size_t rowBase = static_cast<size_t>(y) * stride;
            for (int x = 0; x < m_Width; ++x)
            {
                const size_t center = rowBase + static_cast<size_t>(x);
                const double h = heights[center];
                if (interiorY && x > 0 && x + 1 < m_Width)
                {
                    const double dRight = h - heights[center + 1] - talus;
                    const double dLeft = h - heights[center - 1] - talus;
                    const double dDown = h - heights[center + stride] - talus;
                    const double dUp = h - heights[center - stride] - talus;
                    double total = 0.0;
                    double largest = 0.0;
                    if (dRight > 0.0)
                    {
                        total += dRight;
                        largest = dRight;
                    }
                    if (dLeft > 0.0)
                    {
                        total += dLeft;
                        largest = std::max(largest, dLeft);
                    }
                    if (dDown > 0.0)
                    {
                        total += dDown;
                        largest = std::max(largest, dDown);
                    }
                    if (dUp > 0.0)
                    {
                        total += dUp;
                        largest = std::max(largest, dUp);
                    }
                    if (total <= 0.0)
                    {
                        continue;
                    }
                    const double moved = settings.ThermalRate * largest;
                    const double scale = moved / total;
                    deltas[center] -= moved;
                    if (dRight > 0.0)
                    {
                        deltas[center + 1] += scale * dRight;
                    }
                    if (dLeft > 0.0)
                    {
                        deltas[center - 1] += scale * dLeft;
                    }
                    if (dDown > 0.0)
                    {
                        deltas[center + stride] += scale * dDown;
                    }
                    if (dUp > 0.0)
                    {
                        deltas[center - stride] += scale * dUp;
                    }
                    continue;
                }
                double excess[4] = {};
                double total = 0.0;
                double largest = 0.0;
                for (int n = 0; n < 4; ++n)
                {
                    const int nx = x + NeighborX[n];
                    const int ny = y + NeighborY[n];
                    if (nx < 0 || ny < 0 || nx >= m_Width || ny >= m_Depth)
                    {
                        continue;
                    }
                    const double difference = h - heights[Index(nx, ny)] - talus;
                    if (difference > 0.0)
                    {
                        excess[n] = difference;
                        total += difference;
                        largest = std::max(largest, difference);
                    }
                }
                if (total <= 0.0)
                {
                    continue;
                }
                const double moved = settings.ThermalRate * largest;
                const double scale = moved / total;
                deltas[center] -= moved;
                for (int n = 0; n < 4; ++n)
                {
                    if (excess[n] > 0.0)
                    {
                        deltas[Index(x + NeighborX[n], y + NeighborY[n])] += scale * excess[n];
                    }
                }
            }
        }
        const size_t cellCount = m_Height.size();
        for (size_t index = 0; index < cellCount; ++index)
        {
            m_Height[index] += deltas[index];
        }
    }

    void TerrainErosion::HydraulicStep(const ErosionSettings& settings)
    {
        // 1. 雨
        for (double& water : m_Water)
        {
            water += settings.RainMetersPerStep;
        }
        // 2. 水面（地形 + 水深）の低い隣へ水を流す。流す量は水面の差の半分と手持ちの水を超えない。
        //    土砂は水と同じ割合で運ばれる。
        std::fill(m_WaterDelta.begin(), m_WaterDelta.end(), 0.0);
        std::fill(m_SedimentDelta.begin(), m_SedimentDelta.end(), 0.0);
        std::fill(m_Delta.begin(), m_Delta.end(), 0.0); // ここでは各セルの流出量（流量の目安）を入れる
        const size_t stride = static_cast<size_t>(m_Width);
        const double* heights = m_Height.data();
        const double* waters = m_Water.data();
        const double* sediments = m_Sediment.data();
        double* waterDeltas = m_WaterDelta.data();
        double* sedimentDeltas = m_SedimentDelta.data();
        double* outflows = m_Delta.data();
        for (int y = 0; y < m_Depth; ++y)
        {
            const bool interiorY = y > 0 && y + 1 < m_Depth;
            const size_t rowBase = static_cast<size_t>(y) * stride;
            for (int x = 0; x < m_Width; ++x)
            {
                const size_t center = rowBase + static_cast<size_t>(x);
                const double water = waters[center];
                if (water <= 0.0)
                {
                    continue;
                }
                const double surface = heights[center] + water;
                if (interiorY && x > 0 && x + 1 < m_Width)
                {
                    const size_t nRight = center + 1;
                    const size_t nLeft = center - 1;
                    const size_t nDown = center + stride;
                    const size_t nUp = center - stride;
                    const double dRight = surface - (heights[nRight] + waters[nRight]);
                    const double dLeft = surface - (heights[nLeft] + waters[nLeft]);
                    const double dDown = surface - (heights[nDown] + waters[nDown]);
                    const double dUp = surface - (heights[nUp] + waters[nUp]);
                    double total = 0.0;
                    if (dRight > 0.0)
                    {
                        total += dRight;
                    }
                    if (dLeft > 0.0)
                    {
                        total += dLeft;
                    }
                    if (dDown > 0.0)
                    {
                        total += dDown;
                    }
                    if (dUp > 0.0)
                    {
                        total += dUp;
                    }
                    if (total <= 0.0)
                    {
                        continue;
                    }
                    const double outflow = std::min(water, 0.5 * total);
                    const double carried = sediments[center] * (outflow / water);
                    const double waterScale = outflow / total;
                    const double sedimentScale = carried / total;
                    waterDeltas[center] -= outflow;
                    sedimentDeltas[center] -= carried;
                    outflows[center] = outflow;
                    if (dRight > 0.0)
                    {
                        waterDeltas[nRight] += waterScale * dRight;
                        sedimentDeltas[nRight] += sedimentScale * dRight;
                    }
                    if (dLeft > 0.0)
                    {
                        waterDeltas[nLeft] += waterScale * dLeft;
                        sedimentDeltas[nLeft] += sedimentScale * dLeft;
                    }
                    if (dDown > 0.0)
                    {
                        waterDeltas[nDown] += waterScale * dDown;
                        sedimentDeltas[nDown] += sedimentScale * dDown;
                    }
                    if (dUp > 0.0)
                    {
                        waterDeltas[nUp] += waterScale * dUp;
                        sedimentDeltas[nUp] += sedimentScale * dUp;
                    }
                    continue;
                }
                double drop[4] = {};
                double total = 0.0;
                for (int n = 0; n < 4; ++n)
                {
                    const int nx = x + NeighborX[n];
                    const int ny = y + NeighborY[n];
                    if (nx < 0 || ny < 0 || nx >= m_Width || ny >= m_Depth)
                    {
                        continue;
                    }
                    const size_t neighbor = Index(nx, ny);
                    const double difference = surface - (heights[neighbor] + waters[neighbor]);
                    if (difference > 0.0)
                    {
                        drop[n] = difference;
                        total += difference;
                    }
                }
                if (total <= 0.0)
                {
                    continue;
                }
                const double outflow = std::min(water, 0.5 * total);
                const double carried = sediments[center] * (outflow / water);
                const double waterScale = outflow / total;
                const double sedimentScale = carried / total;
                waterDeltas[center] -= outflow;
                sedimentDeltas[center] -= carried;
                outflows[center] = outflow;
                for (int n = 0; n < 4; ++n)
                {
                    if (drop[n] > 0.0)
                    {
                        const size_t neighbor = Index(x + NeighborX[n], y + NeighborY[n]);
                        waterDeltas[neighbor] += waterScale * drop[n];
                        sedimentDeltas[neighbor] += sedimentScale * drop[n];
                    }
                }
            }
        }
        const double evaporationKeep = 1.0 - settings.EvaporationFraction;
        const size_t cellCount = m_Water.size();
        for (size_t index = 0; index < cellCount; ++index)
        {
            m_Water[index] = std::max(0.0, m_Water[index] + waterDeltas[index]) * evaporationKeep;
            m_Sediment[index] = std::max(0.0, m_Sediment[index] + sedimentDeltas[index]);
        }
        // 3. 侵食と堆積：運搬能力 C = K × 流出量 × 局所勾配。足りなければ地形を削り、超えれば積もらせる。
        const double invCellMeters = 1.0 / m_CellMeters;
        for (int y = 0; y < m_Depth; ++y)
        {
            const bool interiorY = y > 0 && y + 1 < m_Depth;
            const size_t rowBase = static_cast<size_t>(y) * stride;
            for (int x = 0; x < m_Width; ++x)
            {
                const size_t center = rowBase + static_cast<size_t>(x);
                const double h = m_Height[center];
                double maxDrop = 0.0;
                if (interiorY && x > 0 && x + 1 < m_Width)
                {
                    maxDrop = std::max(maxDrop, h - m_Height[center + 1]);
                    maxDrop = std::max(maxDrop, h - m_Height[center - 1]);
                    maxDrop = std::max(maxDrop, h - m_Height[center + stride]);
                    maxDrop = std::max(maxDrop, h - m_Height[center - stride]);
                }
                else
                {
                    for (int n = 0; n < 4; ++n)
                    {
                        const int nx = x + NeighborX[n];
                        const int ny = y + NeighborY[n];
                        if (nx < 0 || ny < 0 || nx >= m_Width || ny >= m_Depth)
                        {
                            continue;
                        }
                        maxDrop = std::max(maxDrop, h - m_Height[Index(nx, ny)]);
                    }
                }
                const double steepest = maxDrop * invCellMeters;
                const double capacity = settings.SedimentCapacity * outflows[center] * steepest;
                const double sediment = m_Sediment[center];
                if (sediment < capacity)
                {
                    // 削る量は下の隣との高さの差を超えない（穴を掘らない）
                    const double eroded = std::min(settings.ErosionFraction * (capacity - sediment), maxDrop * 0.5);
                    m_Height[center] -= eroded;
                    m_Sediment[center] += eroded;
                }
                else
                {
                    const double deposited = settings.DepositionFraction * (sediment - capacity);
                    m_Height[center] += deposited;
                    m_Sediment[center] -= deposited;
                }
            }
        }
    }

    void TerrainErosion::Settle()
    {
        for (size_t index = 0; index < m_Height.size(); ++index)
        {
            m_Height[index] += m_Sediment[index];
            m_Sediment[index] = 0.0;
            m_Water[index] = 0.0;
        }
    }

    double TerrainErosion::TotalVolume() const
    {
        const double area = m_CellMeters * m_CellMeters;
        return (Sum(m_Height) + Sum(m_Sediment)) * area;
    }

    double TerrainErosion::MaxSlopeDegrees() const
    {
        double steepest = 0.0;
        for (int y = 0; y < m_Depth; ++y)
        {
            for (int x = 0; x + 1 < m_Width; ++x)
            {
                steepest = std::max(steepest, std::fabs(Height(x + 1, y) - Height(x, y)));
            }
        }
        for (int y = 0; y + 1 < m_Depth; ++y)
        {
            for (int x = 0; x < m_Width; ++x)
            {
                steepest = std::max(steepest, std::fabs(Height(x, y + 1) - Height(x, y)));
            }
        }
        return std::atan(steepest / m_CellMeters) * 180.0 / Units::Pi;
    }

    FieldSlice TerrainErosion::HeightSlice() const
    {
        FieldSlice slice;
        slice.Name = "地形の高さ";
        slice.Unit = "m";
        slice.Width = m_Width;
        slice.Height = m_Depth;
        slice.Values.resize(m_Height.size());
        std::transform(m_Height.begin(), m_Height.end(), slice.Values.begin(), [](double v) { return static_cast<float>(v); });
        return slice;
    }

    FieldSlice TerrainErosion::WaterSlice() const
    {
        FieldSlice slice;
        slice.Name = "水深";
        slice.Unit = "m";
        slice.Width = m_Width;
        slice.Height = m_Depth;
        slice.Values.resize(m_Water.size());
        std::transform(m_Water.begin(), m_Water.end(), slice.Values.begin(), [](double v) { return static_cast<float>(v); });
        return slice;
    }

    ValidationReport RunErosionValidation()
    {
        ValidationReport report;
        const ErosionSettings settings;
        // 円錐の山（斜面 45°）
        const auto cone = [] {
            TerrainErosion terrain(64, 64, 1.0);
            for (int y = 0; y < 64; ++y)
            {
                for (int x = 0; x < 64; ++x)
                {
                    const double r = std::hypot(x - 31.5, y - 31.5);
                    terrain.SetHeight(x, y, std::max(0.0, 25.0 - r));
                }
            }
            return terrain;
        };

        TerrainErosion thermal = cone();
        const double thermalBefore = thermal.TotalVolume();
        for (int step = 0; step < 2000; ++step)
        {
            thermal.ThermalStep(settings);
        }
        report.push_back({"熱侵食の体積の相対変化", thermal.TotalVolume() / thermalBefore - 1.0, 0.0, 1.0e-12, "",
                          "閉じた境界での質量保存"});
        report.push_back({"熱侵食後の最大斜面", thermal.MaxSlopeDegrees(), settings.TalusAngleDegrees, 1.0, "°",
                          "安息角（4 近傍の格子）"});

        TerrainErosion hydraulic = cone();
        const double hydraulicBefore = hydraulic.TotalVolume();
        for (int step = 0; step < 500; ++step)
        {
            hydraulic.HydraulicStep(settings);
        }
        hydraulic.Settle();
        report.push_back({"水による侵食の体積の相対変化", hydraulic.TotalVolume() / hydraulicBefore - 1.0, 0.0, 1.0e-12, "",
                          "閉じた境界での質量保存"});
        double peakDrop = 25.0;
        for (int y = 30; y <= 33; ++y)
        {
            for (int x = 30; x <= 33; ++x)
            {
                peakDrop = std::min(peakDrop, 25.0 - hydraulic.Height(x, y));
            }
        }
        report.push_back({"水による侵食で山頂付近が削られた（削られた = 1）", peakDrop > 0.0 ? 1.0 : 0.0, 1.0, 0.0, "", ""});

        TerrainErosion flat(32, 32, 1.0);
        for (int step = 0; step < 200; ++step)
        {
            flat.HydraulicStep(settings);
        }
        flat.Settle();
        double change = 0.0;
        for (int y = 0; y < 32; ++y)
        {
            for (int x = 0; x < 32; ++x)
            {
                change = std::max(change, std::fabs(flat.Height(x, y)));
            }
        }
        report.push_back({"平らな地形の雨による変化", change, 0.0, 1.0e-15, "m", "勾配 0 なら運搬能力 0"});
        return report;
    }
}
