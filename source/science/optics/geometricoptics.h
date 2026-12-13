#pragma once

#include "science/core/fieldslice.h"
#include "science/core/validationreport.h"

#include <array>
#include <functional>
#include <vector>

namespace Science
{
    // コースティクス：水面（高さ場）を通った光を、平らな水底まで光線追跡して照度を集める（Photon Tracing）。
    // 光は真上から照度 E で入射し、水面で Fresnel の透過率を掛けて Snell の法則で屈折する。水中の吸収は無視する。
    struct CausticSettings
    {
        int SurfaceCells = 128;   // 水面の高さ場の 1 辺のセル数（周期境界）
        double CellMeters = 0.02; // 水面のセル幅
        double DepthMeters = 0.5; // 静水面から水底までの深さ
        double WaterIndex = 1.333;
        int PhotonsPerCell = 4;   // 1 辺あたり（セルあたり PhotonsPerCell² 本）
    };

    // Receiver coordinates in metres, relative to the water patch centre at the
    // nominal floor. The calm water surface is Y = DepthMeters, with +Y up.
    struct CausticVertex
    {
        double X, Y, Z, U, V;
    };

    struct CausticReceiver
    {
        static constexpr size_t MaxTriangles = 4096;
        std::array<double, 3> ToSun{};
        std::vector<std::array<CausticVertex, 3>> Triangles; // non-overlapping UV0 in [0, 1]
    };

    class CausticTracer
    {
    public:
        // height(x, z) は静水面からの高さ [m]。照度は入射照度 E = 1 に対する比で返す。
        static FieldSlice Trace(const CausticSettings& settings, const std::function<double(double, double)>& height);
        // Finite water patch; return relative irradiance in receiver UV space, not a periodic floor.
        static FieldSlice TraceReceiver(const CausticSettings& settings,
                                        const std::function<double(double, double)>& height,
                                        const CausticReceiver& receiver);
        // 垂直入射の Fresnel 反射率（偏光平均）
        static double NormalReflectance(double index);
        // 1 次元の正弦波 h = a cos(k x) の下で、光線どうしが初めて交差する深さ（コースティクスができる深さ）を
        // 厳密な Snell の法則で探す。
        static double FirstCausticDepth(double amplitude, double wavelength, double index);
    };

    // 蜃気楼：温度の層をなす空気の中の光線を、Snell の不変量 n(z) cos θ = 一定 の常微分方程式で追う。
    struct AtmosphereLayer
    {
        double AirKelvin = 293.15;     // 地面から十分離れた空気の温度
        double GroundExcessKelvin = 15; // 地面で何 K 高いか（負なら冷えた海面の上の上位蜃気楼）
        double ScaleHeightMeters = 0.5; // 温度差が 1/e になる高さ
        double PressurePascals = 101325.0;
        double LinearGradient = 0.0;    // 追加の線形の屈折率勾配 dn/dz [1/m]（検証用）

        double Temperature(double heightMeters) const;
        double Index(double heightMeters) const;
        double IndexGradient(double heightMeters) const;
    };

    struct RayPoint
    {
        double X = 0.0;
        double Z = 0.0;
    };

    class MirageTracer
    {
    public:
        // 高さ startHeight から仰角 elevation [rad] で出た光線を距離 distance まで追う。地面 z = 0 に当たったら止める。
        static std::vector<RayPoint> Trace(const AtmosphereLayer& air, double startHeight, double elevation,
                                           double distance, double step = 0.5);
        // 経路上の n cos θ の最大の相対変化（数値誤差の目安）
        static double InvariantDrift(const AtmosphereLayer& air, double startHeight, double elevation, double distance);
    };

    //  1. 平らな水面の下の照度 = (1 − R) E で一様
    //  2. 波立つ水面でも水底に届くエネルギーの総量 = 透過したエネルギー
    //  3. 正弦波の水面のコースティクスの深さ = 近軸の式 1 / ((1 − 1/n) a k²)
    //  4. 光線の Snell 不変量の保存
    //  5. 一様な屈折率勾配の光線 = 放物線 z = g x² / (2 n)
    //  6. 熱い地面の上で下向きの光線が地面に届かずに曲がり上がる（下位蜃気楼）
    ValidationReport RunOpticsValidation();
}
