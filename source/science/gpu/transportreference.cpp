#include "transportreference.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace Science
{
    namespace
    {
        int WrapIndex(int value, int size)
        {
            return (value % size + size) % size;
        }

        float Lerp(float a, float b, float t)
        {
            return a + t * (b - a);
        }

        float Fetch(const TransportGrid& grid, const std::vector<float>& field, int x, int y, int z)
        {
            return field[grid.Index(WrapIndex(x, grid.SizeX), std::clamp(y, 0, grid.SizeY - 1), WrapIndex(z, grid.SizeZ))];
        }
    }

    void AdvectReference(const TransportGrid& grid, const std::vector<float>& source,
                         const std::vector<std::array<float, 3>>& velocity, float timeStep, std::vector<float>& destination)
    {
        destination.resize(grid.Count());
        const float scale = timeStep / grid.CellMeters;
        for (int z = 0; z < grid.SizeZ; ++z)
        {
            for (int y = 0; y < grid.SizeY; ++y)
            {
                for (int x = 0; x < grid.SizeX; ++x)
                {
                    const size_t index = grid.Index(x, y, z);
                    const float px = x - velocity[index][0] * scale;
                    const float py = std::clamp(y - velocity[index][1] * scale, 0.0f, static_cast<float>(grid.SizeY - 1));
                    const float pz = z - velocity[index][2] * scale;
                    const float bx = std::floor(px);
                    const float by = std::floor(py);
                    const float bz = std::floor(pz);
                    const float tx = px - bx;
                    const float ty = py - by;
                    const float tz = pz - bz;
                    const int cx = static_cast<int>(bx);
                    const int cy = static_cast<int>(by);
                    const int cz = static_cast<int>(bz);
                    const float x00 = Lerp(Fetch(grid, source, cx, cy, cz), Fetch(grid, source, cx + 1, cy, cz), tx);
                    const float x10 = Lerp(Fetch(grid, source, cx, cy + 1, cz), Fetch(grid, source, cx + 1, cy + 1, cz), tx);
                    const float x01 = Lerp(Fetch(grid, source, cx, cy, cz + 1), Fetch(grid, source, cx + 1, cy, cz + 1), tx);
                    const float x11 =
                        Lerp(Fetch(grid, source, cx, cy + 1, cz + 1), Fetch(grid, source, cx + 1, cy + 1, cz + 1), tx);
                    destination[index] = Lerp(Lerp(x00, x10, ty), Lerp(x01, x11, ty), tz);
                }
            }
        }
    }

    void DiffuseReference(const TransportGrid& grid, const std::vector<float>& source, float diffusivity, float timeStep,
                          std::vector<float>& destination)
    {
        destination.resize(grid.Count());
        const float weight = diffusivity * timeStep / (grid.CellMeters * grid.CellMeters);
        for (int z = 0; z < grid.SizeZ; ++z)
        {
            for (int y = 0; y < grid.SizeY; ++y)
            {
                for (int x = 0; x < grid.SizeX; ++x)
                {
                    const float center = source[grid.Index(x, y, z)];
                    float sum = 0.0f;
                    sum += Fetch(grid, source, x - 1, y, z) - center;
                    sum += Fetch(grid, source, x + 1, y, z) - center;
                    sum += Fetch(grid, source, x, y, z - 1) - center;
                    sum += Fetch(grid, source, x, y, z + 1) - center;
                    sum += Fetch(grid, source, x, y - 1, z) - center;
                    sum += Fetch(grid, source, x, y + 1, z) - center;
                    destination[grid.Index(x, y, z)] = center + weight * sum;
                }
            }
        }
    }

    TransportProblem TransportProblem::Make()
    {
        return Make(TransportProblem{}.Grid, 0.002f, 0.5f, 6.0f);
    }

    TransportProblem TransportProblem::Make(const TransportGrid& grid, float angularSpeed, float verticalSpeed,
                                            float radiusCells)
    {
        TransportProblem problem;
        problem.Grid = grid;
        problem.Initial.resize(grid.Count());
        problem.Velocity.resize(grid.Count());
        const float centerX = 0.5f * grid.SizeX;
        const float centerZ = 0.5f * grid.SizeZ;
        for (int z = 0; z < grid.SizeZ; ++z)
        {
            for (int y = 0; y < grid.SizeY; ++y)
            {
                for (int x = 0; x < grid.SizeX; ++x)
                {
                    const size_t index = grid.Index(x, y, z);
                    const float dx = (x - 0.35f * grid.SizeX);
                    const float dy = (y - 0.3f * grid.SizeY);
                    const float dz = (z - 0.5f * grid.SizeZ);
                    problem.Initial[index] = std::exp(-(dx * dx + dy * dy + dz * dz) / (2.0f * radiusCells * radiusCells));
                    // 鉛直軸まわりの剛体回転 + 一様な上昇流
                    const float rx = (x - centerX) * grid.CellMeters;
                    const float rz = (z - centerZ) * grid.CellMeters;
                    problem.Velocity[index] = {-angularSpeed * rz, verticalSpeed, angularSpeed * rx};
                }
            }
        }
        return problem;
    }

    std::vector<float> TransportProblem::SolveOnCpu() const
    {
        std::vector<float> current = Initial;
        std::vector<float> next;
        for (int step = 0; step < Steps; ++step)
        {
            AdvectReference(Grid, current, Velocity, TimeStep, next);
            current.swap(next);
            DiffuseReference(Grid, current, Diffusivity, TimeStep, next);
            current.swap(next);
        }
        return current;
    }

    ValidationReport RunTransportValidation()
    {
        ValidationReport report;
        // 1 次元に近い細長い周期領域で、ガウス分布の分散が σ² + 2Dt に広がることを確かめる。
        TransportGrid grid{256, 1, 1, 1.0f};
        const float diffusivity = 0.1f;
        const float timeStep = 1.0f; // D Δt / h² = 0.1 ≤ 1/6
        const int steps = 500;
        const double initialVariance = 25.0;
        std::vector<float> field(grid.Count());
        for (int x = 0; x < grid.SizeX; ++x)
        {
            const double d = x - 128.0;
            field[x] = static_cast<float>(std::exp(-d * d / (2.0 * initialVariance)));
        }
        const double initialTotal = std::accumulate(field.begin(), field.end(), 0.0);
        std::vector<float> next;
        for (int step = 0; step < steps; ++step)
        {
            DiffuseReference(grid, field, diffusivity, timeStep, next);
            field.swap(next);
        }
        double total = 0.0;
        double variance = 0.0;
        for (int x = 0; x < grid.SizeX; ++x)
        {
            total += field[x];
            variance += field[x] * (x - 128.0) * (x - 128.0);
        }
        variance /= total;
        const double expected = initialVariance + 2.0 * diffusivity * timeStep * steps;
        report.push_back({"拡散 ガウス分布の分散", variance, expected, expected * 0.01, "セル²", "σ²(t) = σ₀² + 2Dt"});
        report.push_back({"拡散 総量の相対変化", total / initialTotal - 1.0, 0.0, 1.0e-5, "", "保存形の差分"});

        // 一様な速度で整数セルだけ動かすと、セミラグランジュ移流は値を厳密に平行移動する。
        TransportGrid shift{32, 8, 32, 10.0f};
        std::vector<float> source(shift.Count());
        for (size_t index = 0; index < source.size(); ++index)
        {
            source[index] = static_cast<float>(index % 97) * 0.01f;
        }
        std::vector<std::array<float, 3>> velocity(shift.Count(), {20.0f, 0.0f, -10.0f});
        std::vector<float> moved;
        AdvectReference(shift, source, velocity, 1.0f, moved); // x へ 2 セル、z へ −1 セル
        double maximumError = 0.0;
        for (int z = 0; z < shift.SizeZ; ++z)
        {
            for (int y = 0; y < shift.SizeY; ++y)
            {
                for (int x = 0; x < shift.SizeX; ++x)
                {
                    const float expectedValue =
                        source[shift.Index((x - 2 + shift.SizeX) % shift.SizeX, y, (z + 1) % shift.SizeZ)];
                    maximumError = std::max(maximumError, std::fabs(double(moved[shift.Index(x, y, z)] - expectedValue)));
                }
            }
        }
        report.push_back({"移流 整数セルの平行移動の誤差", maximumError, 0.0, 1.0e-6, "", "周期境界の厳密解"});
        return report;
    }
}
