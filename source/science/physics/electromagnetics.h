#pragma once

#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"

#include <vector>

namespace Science
{
    // 2 次元の電磁場（TMz：E_z, H_x, H_y）を Yee 格子の FDTD 法で解く（Yee 1966、Taflove & Hagness）。
    // 真空、境界は完全導体（E_z = 0）。単位は SI。
    class ElectromagneticField
    {
    public:
        static constexpr double SpeedOfLight = 299792458.0;
        static constexpr double VacuumPermittivity = 8.8541878128e-12; // F/m（CODATA 2018）
        static constexpr double VacuumPermeability = 1.25663706212e-6; // H/m（CODATA 2018）

        ElectromagneticField() = default;
        ElectromagneticField(int width, int height, double cellMeters);

        // Courant 数 S = c dt / dx。2 次元では S ≤ 1/√2 で安定。
        double TimeStep() const
        {
            return m_TimeStep;
        }
        void Step();
        void Advance(double seconds);
        // 点の電流源（ガウス波形）を足す
        void AddSoftSource(int x, int y, double amplitude);

        double ElectricField(int x, int y) const
        {
            return m_Ez[Index(x, y)];
        }
        double Energy() const; // 単位長さあたりの電磁エネルギー [J/m]
        double TimeSeconds() const
        {
            return m_Time;
        }
        int Width() const
        {
            return m_Width;
        }
        int Height() const
        {
            return m_Height;
        }
        FieldSlice ElectricSlice() const;

    private:
        size_t Index(int x, int y) const
        {
            return static_cast<size_t>(y) * m_Width + x;
        }

        int m_Width = 0;
        int m_Height = 0;
        double m_Cell = 1.0;
        double m_TimeStep = 0.0;
        double m_Time = 0.0;
        std::vector<double> m_Ez, m_Hx, m_Hy;
    };

    //  1. パルスの到達時間から求めた伝搬速度 = c
    //  2. 完全導体の箱の中で電磁エネルギーが保存する
    ValidationReport RunElectromagneticsValidation();

    // 1 次元の静電 Particle-In-Cell 法（Birdsall & Langdon）。電子と一様な正イオンの背景、周期境界。
    // 規格化単位：プラズマ振動数 ω_p = 1、領域の長さ L、電子の電荷/質量 = −1。
    class ElectrostaticPlasma
    {
    public:
        ElectrostaticPlasma() = default;
        ElectrostaticPlasma(int cells, int particles, double length);

        // 位置に正弦波の変位 δx = amplitude sin(2π mode x / L) を与える（冷たいプラズマ振動）
        void Perturb(double amplitude, int mode);
        void Step(double timeStep);

        double FieldEnergy() const;
        double KineticEnergy() const;
        double FieldAt(int cell) const
        {
            return m_Field[cell];
        }
        int Cells() const
        {
            return static_cast<int>(m_Field.size());
        }
        double Length() const
        {
            return m_Length;
        }
        const std::vector<double>& Positions() const
        {
            return m_Position;
        }
        const std::vector<double>& Velocities() const
        {
            return m_Velocity;
        }

    private:
        void SolveField();

        double m_Length = 1.0;
        double m_Charge = 0.0; // 1 粒子の電荷（規格化）
        std::vector<double> m_Position, m_Velocity;
        std::vector<double> m_Density, m_Potential, m_Field;
        bool m_Started = false;
    };

    //  1. 冷たいプラズマ振動の振動数 = ω_p
    //  2. 全エネルギー（運動 + 電場）の保存
    ValidationReport RunPlasmaValidation();
}
