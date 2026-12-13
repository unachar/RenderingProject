// From an x64 VS prompt: cl /std:c++20 /utf-8 /EHsc /O2 /Isource tools/caustic_receiver_test.cpp
// source/science/optics/geometricoptics.cpp source/science/optics/spectral.cpp
#include "science/optics/geometricoptics.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <numeric>

using namespace Science;

namespace
{
    void Check(bool result, const char* message)
    {
        if (!result)
        {
            std::fprintf(stderr, "FAILED: %s\n", message);
            std::exit(1);
        }
    }

    // World x,z in [-0.5, 0.5]. Each sheet owns a distinct UV island.
    void Sheet(CausticReceiver& receiver, double leftY, double rightY, double u0 = 0, double u1 = 1)
    {
        const CausticVertex a{-0.5, leftY, -0.5, u0, 0}, b{0.5, rightY, -0.5, u1, 0};
        const CausticVertex c{-0.5, leftY, 0.5, u0, 1}, d{0.5, rightY, 0.5, u1, 1};
        receiver.Triangles.push_back({a, c, b});
        receiver.Triangles.push_back({b, c, d});
    }

    double Mean(const FieldSlice& slice)
    {
        Check(slice.Values.size() == 32 * 32, "receiver field dimensions");
        return std::accumulate(slice.Values.begin(), slice.Values.end(), 0.0) / slice.Values.size();
    }
}

int main()
{
    Check(AllPassed(RunOpticsValidation()), "unchanged periodic floor and mirage");
    CausticSettings settings;
    settings.SurfaceCells = 32;
    settings.CellMeters = 1.0 / 32;
    settings.DepthMeters = 0.5;
    settings.PhotonsPerCell = 2;
    const double transmission = 1 - CausticTracer::NormalReflectance(settings.WaterIndex);
    const auto flat = [](double, double) { return 0.; };
    auto trace = [&](const CausticReceiver& receiver) {
        return CausticTracer::TraceReceiver(settings, flat, receiver);
    };

    CausticReceiver scene;
    scene.ToSun = {0, 1, 0};
    Sheet(scene, 0, 0);
    const auto floor = trace(scene);
    Check(std::abs(Mean(floor) - transmission) < 1e-6, "Fresnel energy on a level receiver");
    for (float value : floor.Values)
        Check(std::abs(value - transmission) < 1e-5, "no shared-edge seam or UV wrap");

    scene.Triangles.clear();
    Sheet(scene, -0.25, 0.25);
    Check(std::abs(Mean(trace(scene)) - transmission / std::sqrt(1.25)) < 1e-5, "inclined area correction");

    scene.Triangles.clear();
    Sheet(scene, 0, 0, 0, 0.5);
    Sheet(scene, 0.2, 0.2, 0.5, 1);
    const auto step = trace(scene);
    Check(step.At(4, 8) == 0 && step.At(24, 8) > 0.95, "closer step blocks the lower sheet");
    std::reverse(scene.Triangles.begin(), scene.Triangles.end());
    Check(step.Values == trace(scene).Values, "nearest hit independent of draw order");

    scene.Triangles.clear();
    Sheet(scene, 0, 0);
    scene.ToSun = {1, 1, 0};
    const auto angled = trace(scene);
    Check(angled.At(3, 8) > 0.5 && angled.At(29, 8) == 0, "oblique sun; edge rays leave finite footprint");
    scene.ToSun = {0, -1, 0};
    Check(Mean(trace(scene)) == 0, "sun below horizon");
    scene.ToSun = {0, 1, 0};
    scene.Triangles.clear();
    Sheet(scene, 0.7, 0.7);
    Check(Mean(trace(scene)) == 0, "no backwards hits");
    scene.Triangles.clear();
    Sheet(scene, 0, 0);
    const auto wave = [](double x, double z) { return 0.015 * std::sin(18 * x) * std::cos(22 * z); };
    const auto wavy = CausticTracer::TraceReceiver(settings, wave, scene);
    float low, high;
    wavy.Range(low, high);
    Check(high > 1.5 && low < 0.7, "wave focusing and defocusing");
    for (int layer = 1; layer < 48; ++layer)
        Sheet(scene, -layer, -layer);
    Check(trace(scene).Values == floor.Values, "accelerated traversal ignores deeper surfaces");
    scene.Triangles.resize(CausticReceiver::MaxTriangles + 1);
    Check(Mean(trace(scene)) == 0, "oversize mesh rejected, never truncated");
    scene.Triangles.resize(2);
    settings.WaterIndex = std::numeric_limits<double>::quiet_NaN();
    Check(Mean(trace(scene)) == 0, "bad index suppressed");
    std::printf("caustic receiver OK; plane %.6f, stepped %.6f, wavy [%.4f, %.4f]\n",
                Mean(floor), Mean(step), low, high);
}
