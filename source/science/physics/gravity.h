#pragma once

#include "science/core/validationreport.h"

#include <array>
#include <string>
#include <vector>

namespace Science
{
    // 多体の重力（天体物理）。速度 Verlet（kick–drift–kick の蛙跳び法）で、エネルギーが長期に安定する。SI 単位。
    struct Body
    {
        std::string Name;
        double Mass = 0.0;                 // kg
        std::array<double, 3> Position{};  // m
        std::array<double, 3> Velocity{};  // m/s
    };

    class GravitySystem
    {
    public:
        static constexpr double GravitationalConstant = 6.67430e-11; // m³/(kg·s²)（CODATA 2018）
        static constexpr double AstronomicalUnit = 1.495978707e11;   // m（IAU 2012）
        static constexpr double SolarMass = 1.98847e30;              // kg
        static constexpr double EarthMass = 5.9722e24;               // kg

        void Add(const Body& body);
        void Step(double seconds);
        void Advance(double seconds, double maxStep);
        // 内側の惑星（太陽・水星・金星・地球・火星・木星）。円軌道・同一平面で近似した初期条件。
        static GravitySystem InnerSolarSystem();

        double TotalEnergy() const;
        std::array<double, 3> AngularMomentum() const;
        const std::vector<Body>& Bodies() const
        {
            return m_Bodies;
        }
        // 重心を原点・運動量 0 に移す
        void MoveToCenterOfMass();

    private:
        void ComputeAccelerations();

        std::vector<Body> m_Bodies;
        std::vector<std::array<double, 3>> m_Acceleration;
        bool m_AccelerationValid = false;
    };

    //  1. 太陽–地球の公転周期 = Kepler の第 3 法則
    //  2. 全エネルギーの保存
    //  3. 角運動量の保存
    ValidationReport RunGravityValidation();
}
