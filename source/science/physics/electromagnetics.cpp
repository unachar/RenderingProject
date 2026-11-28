#include "electromagnetics.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        constexpr double CourantNumber = 0.5; // 2 次元の上限 1/√2 より小さく取る
    }

    ElectromagneticField::ElectromagneticField(int width, int height, double cellMeters)
        : m_Width(std::max(width, 4)), m_Height(std::max(height, 4)), m_Cell(cellMeters)
    {
        const size_t count = static_cast<size_t>(m_Width) * m_Height;
        m_Ez.assign(count, 0.0);
        m_Hx.assign(count, 0.0);
        m_Hy.assign(count, 0.0);
        m_TimeStep = CourantNumber * m_Cell / SpeedOfLight;
    }

    void ElectromagneticField::Step()
    {
        // H を半刻み進める（E_z(i, j) が格子点、H_x は j + 1/2、H_y は i + 1/2）
        const double h = m_TimeStep / (VacuumPermeability * m_Cell);
        for (int y = 0; y + 1 < m_Height; ++y)
        {
            for (int x = 0; x < m_Width; ++x)
            {
                m_Hx[Index(x, y)] -= h * (m_Ez[Index(x, y + 1)] - m_Ez[Index(x, y)]);
            }
        }
        for (int y = 0; y < m_Height; ++y)
        {
            for (int x = 0; x + 1 < m_Width; ++x)
            {
                m_Hy[Index(x, y)] += h * (m_Ez[Index(x + 1, y)] - m_Ez[Index(x, y)]);
            }
        }
        // E を進める。外周は完全導体なので 0 のまま。
        const double e = m_TimeStep / (VacuumPermittivity * m_Cell);
        for (int y = 1; y + 1 < m_Height; ++y)
        {
            for (int x = 1; x + 1 < m_Width; ++x)
            {
                const double curl = (m_Hy[Index(x, y)] - m_Hy[Index(x - 1, y)]) - (m_Hx[Index(x, y)] - m_Hx[Index(x, y - 1)]);
                m_Ez[Index(x, y)] += e * curl;
            }
        }
        m_Time += m_TimeStep;
    }

    void ElectromagneticField::Advance(double seconds)
    {
        const int steps = static_cast<int>(std::floor(seconds / m_TimeStep));
        for (int step = 0; step < steps; ++step)
        {
            Step();
        }
    }

    void ElectromagneticField::AddSoftSource(int x, int y, double amplitude)
    {
        if (x > 0 && y > 0 && x + 1 < m_Width && y + 1 < m_Height)
        {
            m_Ez[Index(x, y)] += amplitude;
        }
    }

    double ElectromagneticField::Energy() const
    {
        // u = (ε E² + μ H²) / 2。H は E と半刻みずれているので、保存は時間平均で成り立つ。
        double total = 0.0;
        for (size_t index = 0; index < m_Ez.size(); ++index)
        {
            total += VacuumPermittivity * m_Ez[index] * m_Ez[index] +
                     VacuumPermeability * (m_Hx[index] * m_Hx[index] + m_Hy[index] * m_Hy[index]);
        }
        return 0.5 * total * m_Cell * m_Cell;
    }

    FieldSlice ElectromagneticField::ElectricSlice() const
    {
        FieldSlice slice;
        slice.Name = "電場 E_z";
        slice.Unit = "V/m";
        slice.Width = m_Width;
        slice.Height = m_Height;
        slice.Signed = true;
        slice.Values.resize(m_Ez.size());
        std::transform(m_Ez.begin(), m_Ez.end(), slice.Values.begin(), [](double v) { return static_cast<float>(v); });
        return slice;
    }

    ValidationReport RunElectromagneticsValidation()
    {
        ValidationReport report;
        // 1 mm の格子で、中央にガウス状の初期電場を置き、40 mm 離れた点に波の山が届く時刻を測る
        const double cell = 1.0e-3;
        ElectromagneticField field(201, 201, cell);
        for (int y = 90; y <= 110; ++y)
        {
            for (int x = 90; x <= 110; ++x)
            {
                const double r2 = (x - 100.0) * (x - 100.0) + (y - 100.0) * (y - 100.0);
                field.AddSoftSource(x, y, std::exp(-r2 / 8.0));
            }
        }
        const double initialEnergy = field.Energy();
        const int probe = 40;
        double peakTime = 0.0;
        double peakValue = 0.0;
        while (field.TimeSeconds() < 2.0 * probe * cell / ElectromagneticField::SpeedOfLight)
        {
            field.Step();
            const double value = field.ElectricField(100 + probe, 100);
            if (value > peakValue)
            {
                peakValue = value;
                peakTime = field.TimeSeconds();
            }
        }
        // 2 次元の円筒波は山がわずかに遅れて見える（波形の尾）ので、伝搬速度の許容誤差を 3 % にする
        const double speed = probe * cell / peakTime;
        report.push_back({"FDTD の伝搬速度", speed / ElectromagneticField::SpeedOfLight, 1.0, 0.03, "c",
                          "Maxwell 方程式（真空）"});

        // エネルギー：E と H の半刻みのずれによる振動があるので、数刻みの平均で比べる
        double average = 0.0;
        for (int step = 0; step < 200; ++step)
        {
            field.Step();
            average += field.Energy();
        }
        average /= 200.0;
        report.push_back({"完全導体の箱の中の電磁エネルギー（初期 = 1）", average / initialEnergy, 1.0, 0.02, "",
                          "Poynting の定理（損失なし）"});
        return report;
    }

    ElectrostaticPlasma::ElectrostaticPlasma(int cells, int particles, double length) : m_Length(length)
    {
        const int count = std::max(particles, 1);
        m_Position.resize(count);
        m_Velocity.assign(count, 0.0);
        for (int index = 0; index < count; ++index)
        {
            m_Position[index] = (index + 0.5) * length / count;
        }
        m_Density.assign(std::max(cells, 4), 0.0);
        m_Potential.assign(m_Density.size(), 0.0);
        m_Field.assign(m_Density.size(), 0.0);
        // 規格化：電子の数密度 n₀ = 1、ω_p² = n₀ q² / (ε₀ m) = 1 となるよう q/m = −1、ε₀ = 1。
        // 1 粒子は長さ L / N を代表するので、電荷は −L / N。
        m_Charge = -length / count;
    }

    void ElectrostaticPlasma::Perturb(double amplitude, int mode)
    {
        const double k = 2.0 * Units::Pi * mode / m_Length;
        for (double& x : m_Position)
        {
            x += amplitude * std::sin(k * x);
            x = std::fmod(x + m_Length, m_Length);
        }
        m_Started = false;
    }

    void ElectrostaticPlasma::SolveField()
    {
        // 1. 電荷密度（Cloud-In-Cell で格子へ配る）＋一様な正イオンの背景
        const int cells = Cells();
        const double dx = m_Length / cells;
        std::fill(m_Density.begin(), m_Density.end(), 1.0); // イオンの背景（電子と同じ大きさ）
        for (double x : m_Position)
        {
            const double g = x / dx;
            const int i = static_cast<int>(std::floor(g));
            const double f = g - i;
            m_Density[(i % cells + cells) % cells] += m_Charge / dx * (1.0 - f);
            m_Density[((i + 1) % cells + cells) % cells] += m_Charge / dx * f;
        }
        // 2. Gauss の法則 dE/dx = ρ（ε₀ = 1）を積分する：E_{i+1/2} = E_{i−1/2} + ρ_i dx。
        //    周期境界では E の平均を 0 に選ぶ（一様な外部電場はない）。
        double running = 0.0;
        double mean = 0.0;
        std::vector<double> edge(cells, 0.0); // E を半格子点（i + 1/2）で持つ
        for (int i = 0; i < cells; ++i)
        {
            running += m_Density[i] * dx;
            edge[i] = running;
            mean += running;
        }
        mean /= cells;
        for (int i = 0; i < cells; ++i)
        {
            edge[i] -= mean;
        }
        // 格子点の E は両隣の半格子点の平均
        for (int i = 0; i < cells; ++i)
        {
            m_Field[i] = 0.5 * (edge[i] + edge[(i - 1 + cells) % cells]);
        }
    }

    void ElectrostaticPlasma::Step(double timeStep)
    {
        const int cells = Cells();
        const double dx = m_Length / cells;
        const auto fieldAt = [&](double x) {
            const double g = x / dx;
            const int i = static_cast<int>(std::floor(g));
            const double f = g - i;
            return m_Field[(i % cells + cells) % cells] * (1.0 - f) + m_Field[((i + 1) % cells + cells) % cells] * f;
        };
        SolveField();
        if (!m_Started)
        {
            // 蛙跳び法：速度を半刻み戻して始める
            for (size_t p = 0; p < m_Position.size(); ++p)
            {
                m_Velocity[p] -= 0.5 * timeStep * -fieldAt(m_Position[p]);
            }
            m_Started = true;
        }
        for (size_t p = 0; p < m_Position.size(); ++p)
        {
            m_Velocity[p] += timeStep * -fieldAt(m_Position[p]); // q/m = −1
            m_Position[p] = std::fmod(m_Position[p] + timeStep * m_Velocity[p] + m_Length, m_Length);
        }
    }

    double ElectrostaticPlasma::FieldEnergy() const
    {
        double total = 0.0;
        for (double e : m_Field)
        {
            total += e * e;
        }
        return 0.5 * total * m_Length / Cells();
    }

    double ElectrostaticPlasma::KineticEnergy() const
    {
        // 1 粒子の質量 = 電荷の大きさ（q/m = −1）
        double total = 0.0;
        for (double v : m_Velocity)
        {
            total += v * v;
        }
        return 0.5 * std::fabs(m_Charge) * total;
    }

    ValidationReport RunPlasmaValidation()
    {
        ValidationReport report;
        const double length = 2.0 * Units::Pi;
        ElectrostaticPlasma plasma(64, 20000, length);
        plasma.Perturb(0.01, 1);
        const double timeStep = 0.05;
        // 電場のエネルギーは 2 ω_p で振動する。極大の間隔から振動数を求める。
        std::vector<double> peaks;
        double previous = -1.0, beforePrevious = -1.0;
        double totalInitial = -1.0;
        double worstDrift = 0.0;
        for (int step = 0; step < 1200; ++step)
        {
            plasma.Step(timeStep);
            const double energy = plasma.FieldEnergy();
            if (beforePrevious >= 0.0 && previous > beforePrevious && previous > energy)
            {
                peaks.push_back((step - 1) * timeStep);
            }
            beforePrevious = previous;
            previous = energy;
            // 速度は半刻みずれているので、全エネルギーは 50 刻みごとの比較の目安に留める
            const double total = energy + plasma.KineticEnergy();
            if (step == 50)
            {
                totalInitial = total;
            }
            else if (step > 50)
            {
                worstDrift = std::max(worstDrift, std::fabs(total / totalInitial - 1.0));
            }
        }
        double frequency = 0.0;
        if (peaks.size() >= 3)
        {
            const double period = (peaks.back() - peaks.front()) / (peaks.size() - 1);
            frequency = Units::Pi / period; // エネルギーの周期 = π / ω
        }
        report.push_back({"冷たいプラズマ振動の振動数", frequency, 1.0, 0.03, "ω_p", "ω = ω_p（Tonks & Langmuir）"});
        report.push_back({"全エネルギーの最大の相対変化", worstDrift, 0.0, 0.1, "", "蛙跳び法（速度の半刻みのずれを含む）"});
        return report;
    }
}
