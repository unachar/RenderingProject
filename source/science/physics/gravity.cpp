#include "gravity.h"

#include "science/core/unitsystem.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    void GravitySystem::Add(const Body& body)
    {
        m_Bodies.push_back(body);
        m_AccelerationValid = false;
    }

    void GravitySystem::ComputeAccelerations()
    {
        m_Acceleration.assign(m_Bodies.size(), {0.0, 0.0, 0.0});
        for (size_t i = 0; i < m_Bodies.size(); ++i)
        {
            for (size_t j = i + 1; j < m_Bodies.size(); ++j)
            {
                std::array<double, 3> d{};
                double r2 = 0.0;
                for (int a = 0; a < 3; ++a)
                {
                    d[a] = m_Bodies[j].Position[a] - m_Bodies[i].Position[a];
                    r2 += d[a] * d[a];
                }
                const double inverse3 = 1.0 / (r2 * std::sqrt(r2));
                for (int a = 0; a < 3; ++a)
                {
                    m_Acceleration[i][a] += GravitationalConstant * m_Bodies[j].Mass * d[a] * inverse3;
                    m_Acceleration[j][a] -= GravitationalConstant * m_Bodies[i].Mass * d[a] * inverse3;
                }
            }
        }
        m_AccelerationValid = true;
    }

    void GravitySystem::Step(double seconds)
    {
        if (!m_AccelerationValid)
        {
            ComputeAccelerations();
        }
        for (size_t i = 0; i < m_Bodies.size(); ++i)
        {
            for (int a = 0; a < 3; ++a)
            {
                m_Bodies[i].Velocity[a] += 0.5 * seconds * m_Acceleration[i][a];
                m_Bodies[i].Position[a] += seconds * m_Bodies[i].Velocity[a];
            }
        }
        ComputeAccelerations();
        for (size_t i = 0; i < m_Bodies.size(); ++i)
        {
            for (int a = 0; a < 3; ++a)
            {
                m_Bodies[i].Velocity[a] += 0.5 * seconds * m_Acceleration[i][a];
            }
        }
    }

    void GravitySystem::Advance(double seconds, double maxStep)
    {
        const int steps = std::max(1, static_cast<int>(std::ceil(seconds / maxStep)));
        for (int step = 0; step < steps; ++step)
        {
            Step(seconds / steps);
        }
    }

    GravitySystem GravitySystem::InnerSolarSystem()
    {
        // 軌道長半径 [AU] と質量 [kg]（NASA Planetary Fact Sheet）
        struct Planet
        {
            const char* Name;
            double SemiMajorAxis;
            double Mass;
        };
        constexpr Planet planets[] = {{"水星", 0.387, 0.330e24}, {"金星", 0.723, 4.87e24}, {"地球", 1.000, EarthMass},
                                      {"火星", 1.524, 0.642e24}, {"木星", 5.203, 1898e24}};
        GravitySystem system;
        system.Add({"太陽", SolarMass, {0, 0, 0}, {0, 0, 0}});
        double angle = 0.0;
        for (const Planet& planet : planets)
        {
            const double r = planet.SemiMajorAxis * AstronomicalUnit;
            const double speed = std::sqrt(GravitationalConstant * (SolarMass + planet.Mass) / r);
            system.Add({planet.Name, planet.Mass, {r * std::cos(angle), r * std::sin(angle), 0.0},
                        {-speed * std::sin(angle), speed * std::cos(angle), 0.0}});
            angle += 2.1; // 惑星どうしを離して置く
        }
        system.MoveToCenterOfMass();
        return system;
    }

    void GravitySystem::MoveToCenterOfMass()
    {
        double mass = 0.0;
        std::array<double, 3> position{}, momentum{};
        for (const Body& body : m_Bodies)
        {
            mass += body.Mass;
            for (int a = 0; a < 3; ++a)
            {
                position[a] += body.Mass * body.Position[a];
                momentum[a] += body.Mass * body.Velocity[a];
            }
        }
        for (Body& body : m_Bodies)
        {
            for (int a = 0; a < 3; ++a)
            {
                body.Position[a] -= position[a] / mass;
                body.Velocity[a] -= momentum[a] / mass;
            }
        }
        m_AccelerationValid = false;
    }

    double GravitySystem::TotalEnergy() const
    {
        double energy = 0.0;
        for (size_t i = 0; i < m_Bodies.size(); ++i)
        {
            const auto& v = m_Bodies[i].Velocity;
            energy += 0.5 * m_Bodies[i].Mass * (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
            for (size_t j = i + 1; j < m_Bodies.size(); ++j)
            {
                double r2 = 0.0;
                for (int a = 0; a < 3; ++a)
                {
                    const double d = m_Bodies[j].Position[a] - m_Bodies[i].Position[a];
                    r2 += d * d;
                }
                energy -= GravitationalConstant * m_Bodies[i].Mass * m_Bodies[j].Mass / std::sqrt(r2);
            }
        }
        return energy;
    }

    std::array<double, 3> GravitySystem::AngularMomentum() const
    {
        std::array<double, 3> total{};
        for (const Body& body : m_Bodies)
        {
            const auto& r = body.Position;
            const auto& v = body.Velocity;
            total[0] += body.Mass * (r[1] * v[2] - r[2] * v[1]);
            total[1] += body.Mass * (r[2] * v[0] - r[0] * v[2]);
            total[2] += body.Mass * (r[0] * v[1] - r[1] * v[0]);
        }
        return total;
    }

    ValidationReport RunGravityValidation()
    {
        ValidationReport report;
        constexpr double Day = 86400.0;

        // 太陽と地球だけの 2 体：周期は T = 2π √(a³ / (G (M + m)))
        GravitySystem pair;
        const double a = GravitySystem::AstronomicalUnit;
        const double speed = std::sqrt(GravitySystem::GravitationalConstant * (GravitySystem::SolarMass + GravitySystem::EarthMass) / a);
        pair.Add({"太陽", GravitySystem::SolarMass, {0, 0, 0}, {0, 0, 0}});
        pair.Add({"地球", GravitySystem::EarthMass, {a, 0, 0}, {0, speed, 0}});
        pair.MoveToCenterOfMass();
        const double expectedPeriod =
            2.0 * Units::Pi * std::sqrt(a * a * a / (GravitySystem::GravitationalConstant * (GravitySystem::SolarMass + GravitySystem::EarthMass)));
        // 地球の y 座標が負から正へ変わる時刻（1 周）を線形補間で求める
        const double step = 0.05 * Day;
        double time = 0.0;
        double period = 0.0;
        bool wentNegative = false;
        while (time < 1.5 * expectedPeriod)
        {
            const double before = pair.Bodies()[1].Position[1] - pair.Bodies()[0].Position[1];
            pair.Step(step);
            time += step;
            const double y = pair.Bodies()[1].Position[1] - pair.Bodies()[0].Position[1];
            wentNegative = wentNegative || y < 0.0;
            if (wentNegative && before < 0.0 && y >= 0.0)
            {
                period = time - step * y / (y - before);
                break;
            }
        }
        report.push_back({"太陽–地球の公転周期", period / Day, expectedPeriod / Day, 0.01, "日", "Kepler の第 3 法則"});

        GravitySystem solar = GravitySystem::InnerSolarSystem();
        const double energy0 = solar.TotalEnergy();
        const auto momentum0 = solar.AngularMomentum();
        solar.Advance(10.0 * 365.25 * Day, 0.25 * Day); // 10 年、水星の周期 88 日に対して 1/350 の刻み
        report.push_back({"内側の太陽系 10 年の全エネルギーの相対変化", solar.TotalEnergy() / energy0 - 1.0, 0.0, 1.0e-5, "",
                          "シンプレクティック積分"});
        report.push_back({"内側の太陽系 10 年の角運動量の相対変化", solar.AngularMomentum()[2] / momentum0[2] - 1.0, 0.0,
                          1.0e-10, "", "中心力の対称性"});
        return report;
    }
}
