// VS x64 developer prompt: cl /std:c++20 /O2 /EHsc tools\shadow_culling_test.cpp
#include "../source/rendering/shadowcasterfrustum.h"
#include <array>
#include <cmath>
#include <cstdio>
#include <random>

using namespace DirectX;

// Reconstruct the original per-caster, transposed D3D clip planes independently.
static bool Reference(const XMMATRIX& m, const XMFLOAT3& center, float radius)
{
    const XMVECTOR p[] = {XMVectorAdd(m.r[3], m.r[0]), XMVectorSubtract(m.r[3], m.r[0]),
                          XMVectorAdd(m.r[3], m.r[1]), XMVectorSubtract(m.r[3], m.r[1]),
                          m.r[2], XMVectorSubtract(m.r[3], m.r[2])};
    const XMVECTOR c = XMVectorSetW(XMLoadFloat3(&center), 1.0f);
    for (auto plane : p)
    {
        if (XMVectorGetX(XMVector4Dot(XMPlaneNormalize(plane), c)) < -radius)
        {
            return false;
        }
    }
    return true;
}

int main()
{
    const XMMATRIX identity = XMMatrixIdentity();
    const ShadowPages::CasterFrustum box(identity);
    const float outside = std::nextafter(1.5f, 2.0f);
    if (!box.Intersects({1.5f, 0, 0.5f}, 0.5f) || box.Intersects({outside, 0, 0.5f}, 0.5f) ||
        !box.Intersects({0, 0, -0.5f}, 0.5f) || !box.Intersects({0, 0, 1.5f}, 0.5f))
    {
        std::puts("A touching sphere was culled, or a separated sphere was kept.");
        return 1;
    }

    const auto view = XMMatrixLookAtLH(XMVectorSet(-4, 6, -3, 1), XMVectorZero(), XMVectorSet(0, 1, 0, 0));
    const auto crop = XMMatrixTranslation(0.25f, -0.25f, 0) * XMMatrixScaling(4, 4, 1);
    const auto ortho = XMMatrixOrthographicLH(10, 10, 0.1f, 100.0f);
    const auto parent = XMMatrixRotationY(0.71f) * XMMatrixTranslation(1, -1, 2);
    const auto world = XMMatrixScaling(-1, 2, 0.5f) * parent;
    const std::array<XMMATRIX, 6> views = {identity, XMMatrixTranspose(view * ortho * crop),
        XMMatrixTranspose(view * XMMatrixPerspectiveFovLH(1.5f, 1.0f, 0.1f, 50.0f)),
        XMMatrixTranspose(view * XMMatrixOrthographicLH(10, 10, 100.0f, 0.1f)),
        XMMatrixSet(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0), identity};
    std::mt19937 rng(731);
    std::uniform_real_distribution<float> coord(-20.0f, 20.0f), radius(0.0f, 4.0f);
    for (const auto& m : views)
    {
        const ShadowPages::CasterFrustum frustum(m);
        for (int i = 0; i < 4096; ++i)
        {
            XMFLOAT3 center{coord(rng), coord(rng), coord(rng)};
            XMStoreFloat3(&center, XMVector3TransformCoord(XMLoadFloat3(&center), world));
            const float r = radius(rng);
            if (frustum.Intersects(center, r) != Reference(m, center, r))
            {
                std::printf("Visibility differed at caster %d.\n", i);
                return 1;
            }
        }
    }
    std::puts("Shadow caster visibility matches for boundaries and 24576 sphere/view pairs.");
    return 0;
}
