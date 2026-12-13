// VS x64 developer prompt from an isolated output directory: cl /std:c++20 /EHsc /O2 <repo>\tools\asset_placement_preview_test.cpp
#include "../source/editor/assetplacementpreview.h"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <limits>
#include <random>

using namespace DirectX;
using namespace AssetPlacementPreview;

int main()
{
    assert(IsVirtualGeometryExtension(".vgmesh"));
    assert(IsVirtualGeometryExtension(".vgp2"));
    assert(!IsVirtualGeometryExtension(".vgp20"));
    assert(!IsVirtualGeometryExtension(".obj"));
    assert(!IsVirtualGeometryExtension(".prefab"));

    const char path[] = "asset/test.obj";
    const char invalid[] = {'a', 0, 'b', 0};
    assert(PathPayload(path, sizeof(path)) == "asset/test.obj");
    assert(PathPayload(path, sizeof(path) - 1).empty());
    assert(PathPayload(invalid, sizeof(invalid)).empty());
    assert(PathPayload(nullptr, 2).empty());
    assert(PathPayload(path, 1).empty());
    assert(PathPayload(path, 32769).empty());

    XMFLOAT3 point;
    assert(WorldPosition(XMVectorSet(1, 10, 2, 0), XMVectorSet(0.5f, -2, 0, 0), point));
    assert(point.x == 3.5f && point.y == 0.0f && point.z == 2.0f);
    assert(WorldPosition(XMVectorSet(1, 10, 2, 0), XMVectorSet(0.5f, 2, 0, 0), point));
    assert(point.x == 3.5f && point.y == 20.0f && point.z == 2.0f);
    assert(WorldPosition(XMVectorSet(1, 10, 2, 0), XMVectorSet(0.5f, 0, 0, 0), point));
    assert(point.x == 3.5f && point.y == 10.0f && point.z == 2.0f);
    assert(!WorldPosition(XMVectorSet(std::numeric_limits<float>::infinity(), 10, 2, 0), XMVectorSet(0, 2, 0, 0), point));

    const XMFLOAT2 origin(25, 75), size(640, 480);
    const XMMATRIX identity = XMMatrixIdentity();
    const Triangle triangle{{{-0.5f, -0.5f, 0.5f}, {0.5f, -0.5f, 0.5f}, {0, 0.5f, 0.5f}}, 0.5f};
    ScreenFace first, moved, clipped;
    assert(Project(triangle, identity, origin, size, first) && first.Count == 3);
    assert(Project(triangle, XMMatrixTranslation(0.1f, -0.2f, 0), origin, size, moved));
    for (unsigned i = 0; i < first.Count; ++i)
    {
        assert(std::abs(moved.Points[i].x - first.Points[i].x - 32.0f) < 1e-4f);
        assert(std::abs(moved.Points[i].y - first.Points[i].y - 48.0f) < 1e-4f);
    }
    assert(Project(triangle, XMMatrixTranslation(0.8f, 0, 0), origin, size, clipped) && clipped.Count == 4);
    assert(!Project(triangle, XMMatrixTranslation(2.0f, 0, 0), origin, size, clipped));
    assert(!Project(triangle, XMMatrixTranslation(0, 0, -0.6f), origin, size, clipped));
    assert(!Project(triangle, XMMatrixTranslation(0, 0, 0.6f), origin, size, clipped));
    const Triangle crossing{{{-0.25f, -0.25f, -0.5f}, {0.25f, -0.25f, 0.5f}, {0, 0.5f, 0.5f}}, 0.4f};
    assert(Project(crossing, identity, origin, size, clipped) && clipped.Count == 4);

    std::mt19937 rng(49);
    std::uniform_real_distribution<float> x(-4, 4), y(-3, 3), z(-1, 2);
    std::array<Triangle, TriangleBudget> shapes;
    for (auto& shape : shapes)
    {
        for (auto& vertex : shape.Points)
        {
            vertex = {x(rng), y(rng), z(rng)};
        }
        shape.Shade = 0.75f;
    }
    unsigned visible = 0;
    const auto start = std::chrono::steady_clock::now();
    constexpr unsigned frames = 30;
    for (unsigned frame = 0; frame < frames; ++frame)
    {
        const auto offset = XMMatrixTranslation(frame * 0.005f, 0, 0);
        for (const auto& shape : shapes)
        {
            ScreenFace face;
            if (!Project(shape, offset, origin, size, face))
            {
                continue;
            }
            ++visible;
            assert(face.Count >= 3 && face.Count <= face.Points.size());
            assert(std::isfinite(face.Depth) && face.Depth >= -1e-4f && face.Depth <= 1.0001f);
            for (unsigned i = 0; i < face.Count; ++i)
            {
                const auto& p = face.Points[i];
                assert(p.x >= origin.x - 1e-3f && p.y >= origin.y - 1e-3f);
                assert(p.x <= origin.x + size.x + 1e-3f && p.y <= origin.y + size.y + 1e-3f);
            }
        }
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    assert(visible > 30000);
    std::printf("Asset placement preview: %u projections (%u clipped faces), %.3f ms per %zu projections\n",
                frames * static_cast<unsigned>(shapes.size()), visible, ms / frames, shapes.size());
}
