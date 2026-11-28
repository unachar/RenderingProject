#pragma once

// 科学計算はすべて SI 単位（m, kg, s, K, Pa, J, W）で行う。
// 表示用の単位（°C, hPa, km, g/kg など）への変換は、この名前空間の関数を通して UI 側だけで行う。
namespace Science::Units
{
    // ---- 定義値・基礎物理定数（CODATA 2018）
    constexpr double Pi = 3.14159265358979323846;
    constexpr double StandardGravity = 9.80665;           // m/s²（CGPM 1901 の定義値）
    constexpr double StefanBoltzmann = 5.670374419e-8;   // W/(m²·K⁴)
    constexpr double KelvinOffset = 273.15;               // K（0 °C）
    constexpr double StandardPressure = 100000.0;         // Pa（温位の基準気圧 p₀）
    constexpr double StandardSeaLevelPressure = 101325.0; // Pa（ICAO 標準大気）

    // ---- 換算
    constexpr double CelsiusToKelvin(double celsius)
    {
        return celsius + KelvinOffset;
    }
    constexpr double KelvinToCelsius(double kelvin)
    {
        return kelvin - KelvinOffset;
    }
    constexpr double HectopascalsToPascals(double hectopascals)
    {
        return hectopascals * 100.0;
    }
    constexpr double PascalsToHectopascals(double pascals)
    {
        return pascals / 100.0;
    }
    constexpr double PerCubicCentimeterToPerCubicMeter(double perCubicCentimeter)
    {
        return perCubicCentimeter * 1.0e6;
    }
    constexpr double KelvinPerDayToKelvinPerSecond(double kelvinPerDay)
    {
        return kelvinPerDay / 86400.0;
    }
    constexpr double KelvinPerKilometerToKelvinPerMeter(double kelvinPerKilometer)
    {
        return kelvinPerKilometer / 1000.0;
    }
}
