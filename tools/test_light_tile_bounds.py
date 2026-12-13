"""CPU regression for Forward+/Deferred light tiles. Linux: put DirectXMath and sal.h on CPATH."""
import os
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def section(path, start, end):
    text = (ROOT / path).read_text(encoding="utf-8-sig")
    first = text.index(start)
    return text[first:text.index(end, first)]


def fixture():
    # Compile the production filter and attenuation function. Only the ray/sphere oracle is independent.
    bounds = section("source/rendering/lightingresources.cpp", "    const float projectionX = fabsf", "\n    };")
    radius = section("source/ecs/componentmanager.h", "inline float LightInfluenceRadius(", "\n}")
    attenuation = section("shader/hlsl/StageLighting.hlsli", "float StageRangeAttenuation(", "\n}")
    tile = section("source/rendering/rendererstate.h", "static constexpr UINT g_kLIGHT_TILE_SIZE", ";")
    return r'''
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdio>
#include "scenedepth.h"
using namespace DirectX;
using namespace std;
using UINT = unsigned;
enum class LightType { Directional, Point, Spot, Capsule };
struct LightComponent {
    LightType Type = LightType::Point;
    float Range = 1, CapsuleLength = 0, CapsuleRadius = 0;
};
float saturate(float v) { return clamp(v, 0.f, 1.f); }
float smoothstep(float a, float b, float x) {
    const float t = saturate((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}
''' + tile + ";\n" + radius + "\n}\n" + attenuation + r'''
}

int cases, hits, missed, lost;
void check(UINT sceneWidth, UINT sceneHeight, XMMATRIX cameraProjection, XMFLOAT3 position,
           LightComponent light = {}, double nearZ = .1, bool expectFull = false, bool expectOutside = false)
{
    const auto cameraView = XMMatrixIdentity();
    const UINT tileCountX = (sceneWidth + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE;
    const UINT tileCountY = (sceneHeight + g_kLIGHT_TILE_SIZE - 1) / g_kLIGHT_TILE_SIZE;
''' + bounds + r'''
    };
    UINT x0 = 0, x1 = 0, y0 = 0, y1 = 0;
    const bool found = calculateTileBounds(light, position, x0, y0, x1, y1);
    ++cases;
    if (found)
        assert(x0 <= x1 && x1 < tileCountX && y0 <= y1 && y1 < tileCountY);
    if (expectFull)
        assert(found && !x0 && !y0 && x1 + 1 == tileCountX && y1 + 1 == tileCountY);
    if (expectOutside)
        assert(!found);
    if (light.Type == LightType::Directional || expectFull)
        return;

    // Independent oracle: closest point to the light along each pixel-center view ray, clipped to its near plane.
    XMFLOAT4X4 m;
    XMStoreFloat4x4(&m, cameraProjection);
    const bool ortho = SceneDepth::IsOrthographic(m);
    const auto shift = SceneDepth::ProjectionJitter(m);
    const float influence = LightInfluenceRadius(light);
    int covered = 0;
    for (UINT y = 0; y < sceneHeight; ++y)
    {
        const double v = (1 - 2 * (y + .5) / sceneHeight - shift.y) / m._22;
        for (UINT x = 0; x < sceneWidth; ++x)
        {
            const double u = (2 * (x + .5) / sceneWidth - 1 - shift.x) / m._11;
            const double z = max(nearZ, ortho ? double(position.z)
                            : (u * position.x + v * position.y + position.z) / (1 + u*u + v*v));
            const double dx = (ortho ? u : u*z) - position.x, dy = (ortho ? v : v*z) - position.y;
            const double dz = z - position.z;
            if (StageRangeAttenuation(float(sqrt(dx*dx + dy*dy + dz*dz)), influence, 0.f) <= .000001f)
                continue;
            ++covered;
            const UINT tileX = x / g_kLIGHT_TILE_SIZE, tileY = y / g_kLIGHT_TILE_SIZE;
            if (!found || tileX < x0 || tileX > x1 || tileY < y0 || tileY > y1)
                ++missed;
        }
    }
    hits += covered;
    lost += !found && covered > 0;
}

int main()
{
    for (float x : {8.f, 11.4f, 16.f, 19.5f})
    {
        const float fov = XMConvertToRadians(x > 12 ? 90.f : 60.f);
        check(1920, 1080, SceneDepth::InfiniteReverseZPerspectiveLH(fov, 16.f / 9, .1f), {x, 0, 10});
    }
    constexpr float aspect = 321.f / 179;
    for (float n : {.001f, .1f, 1.f})
    {
        const XMMATRIX projections[] = {
            SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV2, aspect, n),
            XMMatrixPerspectiveFovLH(XM_PIDIV2, aspect, n, 100.f),
            XMMatrixPerspectiveFovLH(XM_PIDIV2, aspect, 100.f, n),
            XMMatrixOrthographicLH(20 * aspect, 20.f, n, 100.f),
            SceneDepth::ReverseZOrthographicLH(20.f, aspect, n, 100.f),
            XMMatrixPerspectiveFovLH(XM_PIDIV2, aspect, 1.e8f, n),
            SceneDepth::ReverseZOrthographicLH(20.f, aspect, n, 1.e8f),
            XMMatrixPerspectiveOffCenterLH(-n, 2*n, -n, n, n, 100.f)};
        for (const auto& projection : projections)
        {
            for (float pixel : {0.f, -.49f, .49f})
            {
                XMFLOAT4X4 m;
                XMStoreFloat4x4(&m, projection);
                const auto offset = SceneDepth::ProjectionJitter(m);
                SceneDepth::SetProjectionJitter(m, {offset.x + 2 * pixel / 321, offset.y - 2 * pixel / 179});
                const auto jittered = XMLoadFloat4x4(&m);
                for (float x : {0.f, 8.f, -8.f, 16.f, -16.f, 19.5f, -19.5f})
                    for (float y : {0.f, -10.f, 10.f})
                        check(321, 179, jittered, {x, y, 10}, {}, n);
                check(321, 179, jittered, {17, 6, 10}, {LightType::Spot, 2}, n);
                check(321, 179, jittered, {-17, 6, 10}, {LightType::Capsule, 1, 2, .2f}, n);
                check(321, 179, jittered, {0, 0, .04f}, {LightType::Point, .02f}, n, false, n >= .1f && m._43 != 1.f);
                check(321, 179, jittered, {0, 0, n}, {}, n, true);
                check(321, 179, jittered, {0, 0, -3}, {LightType::Directional}, n, true);
                check(321, 179, jittered, {2000, 0, 10}, {}, n, false, true);
            }
        }
    }
    // Reconstructing near from a reverse-Z orthographic matrix can round .1 up to .1192 here.
    check(321, 179, SceneDepth::ReverseZOrthographicLH(20, aspect, .1f, 1.e6f),
          {0, 0, .099f}, {LightType::Point, .01f});
    // Very large, nearly eye-touching spheres: projected bounds exceed signed 32-bit pixel coordinates.
    const auto proj = SceneDepth::InfiniteReverseZPerspectiveLH(XM_PIDIV4, aspect, .001f);
    check(1280, 720, proj, {65536, 0, nextafterf(65536.f, 70000.f)}, {LightType::Point, 65536}, .001);
    check(1280, 720, proj, {-65536, 0, nextafterf(65536.f, 70000.f)}, {LightType::Point, 65536}, .001);
    check(321, 179, proj, {0, 0, 1}, {}, .001, true);
    check(321, 179, proj, {0, 0, 0}, {}, .001, true);
    check(321, 179, XMMatrixScaling(1, 1, 0), {0, 0, 3}, {}, .1, true);
    printf("%d light bounds, %d lit pixel candidates, %d missed, %d lights dropped\n", cases, hits, missed, lost);
    return missed != 0 || hits == 0;
}
'''


def test_light_tile_bounds():
    with tempfile.TemporaryDirectory() as tmp:
        source = Path(tmp) / "bounds.cpp"
        source.write_text(fixture(), encoding="utf-8")
        include = ROOT / "source/rendering"
        if os.name == "nt":
            executable = Path(tmp) / "bounds.exe"
            flags = ["/nologo", "/std:c++20", "/EHsc", "/utf-8", "/O2", f"/I{include}", source]
        else:
            executable = Path(tmp) / "bounds"
            flags = ["-std=c++20", "-O2", f"-I{include}", source, "-o", executable]
        subprocess.run([os.environ.get("CXX", "cl" if os.name == "nt" else "c++"), *flags], check=True, cwd=tmp)
        subprocess.run([executable], check=True, cwd=tmp)


if __name__ == "__main__":
    test_light_tile_bounds()
