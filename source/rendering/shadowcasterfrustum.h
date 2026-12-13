#pragma once
#include <DirectXMath.h>

namespace ShadowPages
{
    // The input is already transposed: the rows are columns of the original clip matrix.
    struct CasterFrustum
    {
        explicit CasterFrustum(const DirectX::XMMATRIX& m)
        {
            using namespace DirectX;
            Planes[0] = XMPlaneNormalize(XMVectorAdd(m.r[3], m.r[0]));
            Planes[1] = XMPlaneNormalize(XMVectorSubtract(m.r[3], m.r[0]));
            Planes[2] = XMPlaneNormalize(XMVectorAdd(m.r[3], m.r[1]));
            Planes[3] = XMPlaneNormalize(XMVectorSubtract(m.r[3], m.r[1]));
            Planes[4] = XMPlaneNormalize(m.r[2]);
            Planes[5] = XMPlaneNormalize(XMVectorSubtract(m.r[3], m.r[2]));
        }

        bool Intersects(const DirectX::XMFLOAT3& center, float radius) const
        {
            using namespace DirectX;
            const XMVECTOR worldCenter = XMVectorSetW(XMLoadFloat3(&center), 1.0f);
            for (const auto& plane : Planes)
            {
                // Keep touching spheres and the original non-rejecting comparison for NaNs.
                if (XMVectorGetX(XMVector4Dot(plane, worldCenter)) < -radius)
                {
                    return false;
                }
            }
            return true;
        }

      private:
        DirectX::XMVECTOR Planes[6];
    };
} // namespace ShadowPages
