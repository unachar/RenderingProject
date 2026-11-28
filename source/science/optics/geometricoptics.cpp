#include "geometricoptics.h"

#include "science/core/unitsystem.h"
#include "spectral.h"

#include <algorithm>
#include <cmath>

namespace Science
{
    namespace
    {
        struct Vector3
        {
            double X, Y, Z;
        };

        Vector3 Normalize(const Vector3& v)
        {
            const double length = std::sqrt(v.X * v.X + v.Y * v.Y + v.Z * v.Z);
            return {v.X / length, v.Y / length, v.Z / length};
        }

        double Dot(const Vector3& a, const Vector3& b)
        {
            return a.X * b.X + a.Y * b.Y + a.Z * b.Z;
        }

        // Snell の法則で屈折した方向（全反射は起きない：空気 → 水）と、Fresnel の透過率（偏光平均）
        Vector3 Refract(const Vector3& incident, const Vector3& normal, double ratio, double index, double& transmittance)
        {
            const double cosI = -Dot(incident, normal);
            const double sin2T = ratio * ratio * (1.0 - cosI * cosI);
            const double cosT = std::sqrt(std::max(0.0, 1.0 - sin2T));
            const double rs = (cosI - index * cosT) / (cosI + index * cosT);
            const double rp = (index * cosI - cosT) / (index * cosI + cosT);
            transmittance = 1.0 - 0.5 * (rs * rs + rp * rp);
            return Normalize({ratio * incident.X + (ratio * cosI - cosT) * normal.X,
                              ratio * incident.Y + (ratio * cosI - cosT) * normal.Y,
                              ratio * incident.Z + (ratio * cosI - cosT) * normal.Z});
        }

        // 1 次元の正弦波の水面を通った光線が、深さ depth で届く水平位置
        double LandingPosition(double x, double depth, double amplitude, double waveNumber, double index)
        {
            const double surface = amplitude * std::cos(waveNumber * x);
            const double slope = -amplitude * waveNumber * std::sin(waveNumber * x);
            const Vector3 normal = Normalize({-slope, 1.0, 0.0});
            double transmittance = 0.0;
            const Vector3 direction = Refract({0.0, -1.0, 0.0}, normal, 1.0 / index, index, transmittance);
            const double travel = (surface + depth) / -direction.Y;
            return x + travel * direction.X;
        }
    }

    double CausticTracer::NormalReflectance(double index)
    {
        const double r = (index - 1.0) / (index + 1.0);
        return r * r;
    }

    FieldSlice CausticTracer::Trace(const CausticSettings& s, const std::function<double(double, double)>& height)
    {
        const int n = std::max(s.SurfaceCells, 4);
        const int photons = std::max(s.PhotonsPerCell, 1);
        const double size = n * s.CellMeters;
        const double spacing = s.CellMeters / photons;
        // 1 本の光子が運ぶエネルギー：E × 面積 spacing²。照度の比 = 届いたエネルギー / (E × セル面積)。
        const double photonShare = 1.0 / (photons * photons);
        const double h = 0.25 * spacing; // 法線の中心差分の幅

        FieldSlice slice;
        slice.Name = "水底の照度（入射 = 1）";
        slice.Width = n;
        slice.Height = n;
        slice.Values.assign(static_cast<size_t>(n) * n, 0.0f);
        std::vector<double> accumulated(slice.Values.size(), 0.0);
        for (int pz = 0; pz < n * photons; ++pz)
        {
            for (int px = 0; px < n * photons; ++px)
            {
                const double x = (px + 0.5) * spacing;
                const double z = (pz + 0.5) * spacing;
                const double y = height(x, z);
                const double slopeX = (height(x + h, z) - height(x - h, z)) / (2.0 * h);
                const double slopeZ = (height(x, z + h) - height(x, z - h)) / (2.0 * h);
                const Vector3 normal = Normalize({-slopeX, 1.0, -slopeZ});
                double transmittance = 0.0;
                const Vector3 direction = Refract({0.0, -1.0, 0.0}, normal, 1.0 / s.WaterIndex, s.WaterIndex, transmittance);
                const double travel = (y + s.DepthMeters) / -direction.Y;
                double landX = std::fmod(x + travel * direction.X, size);
                double landZ = std::fmod(z + travel * direction.Z, size);
                landX += landX < 0.0 ? size : 0.0;
                landZ += landZ < 0.0 ? size : 0.0;
                // 双線形に配って、ビンの境界でのちらつきを抑える
                const double gx = landX / s.CellMeters - 0.5;
                const double gz = landZ / s.CellMeters - 0.5;
                const int x0 = static_cast<int>(std::floor(gx));
                const int z0 = static_cast<int>(std::floor(gz));
                const double fx = gx - x0;
                const double fz = gz - z0;
                const double energy = transmittance * photonShare;
                for (int dz = 0; dz <= 1; ++dz)
                {
                    for (int dx = 0; dx <= 1; ++dx)
                    {
                        const int cx = ((x0 + dx) % n + n) % n;
                        const int cz = ((z0 + dz) % n + n) % n;
                        const double weight = (dx ? fx : 1.0 - fx) * (dz ? fz : 1.0 - fz);
                        accumulated[static_cast<size_t>(cz) * n + cx] += energy * weight;
                    }
                }
            }
        }
        for (size_t index = 0; index < accumulated.size(); ++index)
        {
            slice.Values[index] = static_cast<float>(accumulated[index]);
        }
        return slice;
    }

    double CausticTracer::FirstCausticDepth(double amplitude, double wavelength, double index)
    {
        const double k = 2.0 * Units::Pi / wavelength;
        // 深さ d で写像 x → X(x) が単調でなくなる（dX/dx ≤ 0 の点がある）最小の d を二分法で探す
        const auto folds = [&](double depth) {
            const int samples = 2000;
            double previous = LandingPosition(0.0, depth, amplitude, k, index);
            for (int i = 1; i <= samples; ++i)
            {
                const double x = wavelength * i / samples;
                const double current = LandingPosition(x, depth, amplitude, k, index);
                if (current <= previous)
                {
                    return true;
                }
                previous = current;
            }
            return false;
        };
        double low = 0.0;
        double high = 1.0;
        while (!folds(high) && high < 1.0e6)
        {
            high *= 2.0;
        }
        for (int iteration = 0; iteration < 60; ++iteration)
        {
            const double middle = 0.5 * (low + high);
            (folds(middle) ? high : low) = middle;
        }
        return high;
    }

    double AtmosphereLayer::Temperature(double heightMeters) const
    {
        return AirKelvin + GroundExcessKelvin * std::exp(-std::max(heightMeters, 0.0) / ScaleHeightMeters);
    }

    double AtmosphereLayer::Index(double heightMeters) const
    {
        return Spectral::AirRefractiveIndex(PressurePascals, Temperature(heightMeters)) + LinearGradient * heightMeters;
    }

    double AtmosphereLayer::IndexGradient(double heightMeters) const
    {
        // n − 1 = 77.6e-6 (p/hPa) / T → dn/dz = −(n − 1) / T × dT/dz
        const double temperature = Temperature(heightMeters);
        const double dTdz = -GroundExcessKelvin / ScaleHeightMeters * std::exp(-std::max(heightMeters, 0.0) / ScaleHeightMeters);
        const double refractivity = Spectral::AirRefractiveIndex(PressurePascals, temperature) - 1.0;
        return -refractivity / temperature * dTdz + LinearGradient;
    }

    std::vector<RayPoint> MirageTracer::Trace(const AtmosphereLayer& air, double startHeight, double elevation,
                                             double distance, double step)
    {
        // 状態 (z, p)、p = dz/dx。光線の式 d²z/dx² = (1 + p²) (dn/dz) / n を 4 次の Runge–Kutta で解く。
        const auto acceleration = [&](double z, double p) { return (1.0 + p * p) * air.IndexGradient(z) / air.Index(z); };
        std::vector<RayPoint> path;
        double x = 0.0;
        double z = startHeight;
        double p = std::tan(elevation);
        path.push_back({x, z});
        while (x < distance)
        {
            const double dx = std::min(step, distance - x);
            const double k1z = p, k1p = acceleration(z, p);
            const double k2z = p + 0.5 * dx * k1p, k2p = acceleration(z + 0.5 * dx * k1z, p + 0.5 * dx * k1p);
            const double k3z = p + 0.5 * dx * k2p, k3p = acceleration(z + 0.5 * dx * k2z, p + 0.5 * dx * k2p);
            const double k4z = p + dx * k3p, k4p = acceleration(z + dx * k3z, p + dx * k3p);
            z += dx / 6.0 * (k1z + 2.0 * k2z + 2.0 * k3z + k4z);
            p += dx / 6.0 * (k1p + 2.0 * k2p + 2.0 * k3p + k4p);
            x += dx;
            if (z <= 0.0)
            {
                path.push_back({x, 0.0});
                break;
            }
            path.push_back({x, z});
        }
        return path;
    }

    double MirageTracer::InvariantDrift(const AtmosphereLayer& air, double startHeight, double elevation, double distance)
    {
        const auto path = Trace(air, startHeight, elevation, distance, 0.5);
        const double initial = air.Index(startHeight) * std::cos(elevation);
        double worst = 0.0;
        for (size_t i = 1; i + 1 < path.size(); ++i)
        {
            const double slope = (path[i + 1].Z - path[i - 1].Z) / (path[i + 1].X - path[i - 1].X);
            const double invariant = air.Index(path[i].Z) / std::sqrt(1.0 + slope * slope);
            worst = std::max(worst, std::fabs(invariant / initial - 1.0));
        }
        return worst;
    }

    ValidationReport RunOpticsValidation()
    {
        ValidationReport report;
        CausticSettings settings;
        settings.SurfaceCells = 64;
        const double transmitted = 1.0 - CausticTracer::NormalReflectance(settings.WaterIndex);
        const FieldSlice flat = CausticTracer::Trace(settings, [](double, double) { return 0.0; });
        float low = 0.0f, high = 0.0f;
        flat.Range(low, high);
        report.push_back({"平らな水面の下の照度（最小）", low, transmitted, 1.0e-5, "E", "(1 − R) E"});
        report.push_back({"平らな水面の下の照度（最大）", high, transmitted, 1.0e-5, "E", "(1 − R) E"});

        // 周期境界に合う波：1 辺 1.28 m に 4 波長と 3 波長
        const double size = settings.SurfaceCells * settings.CellMeters;
        const auto wave = [&](double x, double z) {
            return 0.004 * std::cos(2.0 * Units::Pi * 4.0 * x / size) + 0.003 * std::sin(2.0 * Units::Pi * 3.0 * z / size);
        };
        const FieldSlice wavy = CausticTracer::Trace(settings, wave);
        double received = 0.0;
        for (float value : wavy.Values)
        {
            received += value;
        }
        // 透過率は入射角でわずかに変わるので、光子ごとの透過率の和と比べる代わりに、許容誤差を (1 − R) の 1 % にする
        report.push_back({"波立つ水面の下のエネルギー総量（セル平均）", received / wavy.Values.size(), transmitted,
                          0.01 * transmitted, "E", "エネルギー保存"});

        const double amplitude = 0.002;
        const double wavelength = 0.3;
        const double k = 2.0 * Units::Pi / wavelength;
        const double paraxial = 1.0 / ((1.0 - 1.0 / 1.333) * amplitude * k * k);
        report.push_back({"正弦波の水面のコースティクスの深さ", CausticTracer::FirstCausticDepth(amplitude, wavelength, 1.333),
                          paraxial, 0.03 * paraxial, "m", "近軸の式 1 / ((1 − 1/n) a k²)"});

        AtmosphereLayer hot;
        report.push_back({"蜃気楼の光線の Snell 不変量の変化", MirageTracer::InvariantDrift(hot, 1.6, -0.003, 600.0), 0.0,
                          1.0e-8, "", "n(z) cos θ = 一定"});

        AtmosphereLayer linear;
        linear.GroundExcessKelvin = 0.0;
        linear.LinearGradient = 1.0e-6; // 上ほど屈折率が大きい（光線は上に曲がる）
        const auto path = MirageTracer::Trace(linear, 10.0, 0.0, 1000.0);
        const double n0 = linear.Index(10.0);
        report.push_back({"一様な勾配の光線の 1 km 先の高さの変化", path.back().Z - 10.0, linear.LinearGradient * 1.0e6 / (2.0 * n0),
                          0.002, "m", "z = g x² / (2 n)"});

        const auto mirage = MirageTracer::Trace(hot, 1.6, -0.004, 1500.0);
        double lowest = 1.0e9;
        for (const RayPoint& point : mirage)
        {
            lowest = std::min(lowest, point.Z);
        }
        report.push_back({"下位蜃気楼：下向きの光線が地面に届かない（届かない = 1）",
                          lowest > 0.0 && mirage.back().Z > lowest ? 1.0 : 0.0, 1.0, 0.0, "", "熱い地面 +15 K"});
        return report;
    }
}
