#pragma once

#include <DirectXMath.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string_view>

namespace AssetPlacementPreview
{
    inline constexpr size_t TriangleBudget = 2048;

    inline bool IsVirtualGeometryExtension(std::string_view extension)
    {
        return extension == ".vgmesh" || extension == ".vgp2";
    }

    inline std::string_view PathPayload(const void* data, int bytes)
    {
        if (!data || bytes < 2 || bytes > 32768)
        {
            return {};
        }
        const auto* text = static_cast<const char*>(data);
        return std::memchr(text, 0, bytes) == text + bytes - 1 ? std::string_view(text, bytes - 1)
                                                            : std::string_view{};
    }

    inline bool WorldPosition(DirectX::FXMVECTOR origin, DirectX::FXMVECTOR direction, DirectX::XMFLOAT3& position)
    {
        using namespace DirectX;
        const float directionY = XMVectorGetY(direction);
        float distance = std::abs(directionY) > 0.0001f ? -XMVectorGetY(origin) / directionY : 5.0f;
        if (distance < 0.0f)
        {
            distance = 5.0f;
        }
        XMStoreFloat3(&position, XMVectorAdd(origin, XMVectorScale(direction, distance)));
        return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z);
    }

    struct Triangle
    {
        DirectX::XMFLOAT3 Points[3];
        float Shade;
    };

    struct ScreenFace
    {
        std::array<DirectX::XMFLOAT2, 9> Points;
        unsigned Count = 0;
        float Depth = 0;
        float Shade = 1;
    };

    inline bool Project(const Triangle& triangle, DirectX::FXMMATRIX worldViewProjection,
                        DirectX::XMFLOAT2 origin, DirectX::XMFLOAT2 size, ScreenFace& face)
    {
        using namespace DirectX;
        XMVECTOR points[9], clipped[9];
        unsigned count = 3;
        for (unsigned i = 0; i < count; ++i)
        {
            points[i] = XMVector4Transform(XMVectorSetW(XMLoadFloat3(&triangle.Points[i]), 1), worldViewProjection);
            if (XMVector4IsNaN(points[i]) || XMVector4IsInfinite(points[i]))
            {
                return false;
            }
        }
        const XMVECTOR planes[] = {XMVectorSet(1, 0, 0, 1), XMVectorSet(-1, 0, 0, 1), XMVectorSet(0, 1, 0, 1),
                                   XMVectorSet(0, -1, 0, 1), XMVectorSet(0, 0, 1, 0), XMVectorSet(0, 0, -1, 1)};
        for (const auto& plane : planes)
        {
            unsigned outputCount = 0;
            auto previous = points[count - 1];
            float previousDistance = XMVectorGetX(XMVector4Dot(previous, plane));
            for (unsigned i = 0; i < count; ++i)
            {
                const auto current = points[i];
                const float distance = XMVectorGetX(XMVector4Dot(current, plane));
                if ((previousDistance < 0) != (distance < 0))
                {
                    clipped[outputCount++] =
                        XMVectorLerp(previous, current, previousDistance / (previousDistance - distance));
                }
                if (distance >= 0)
                {
                    clipped[outputCount++] = current;
                }
                previous = current;
                previousDistance = distance;
            }
            if (outputCount < 3)
            {
                return false;
            }
            count = outputCount;
            std::copy_n(clipped, count, points);
        }
        float depth = 0;
        float area = 0;
        for (unsigned i = 0; i < count; ++i)
        {
            const float w = (std::max)(XMVectorGetW(points[i]), 1e-6f);
            face.Points[i] = {origin.x + (0.5f + 0.5f * XMVectorGetX(points[i]) / w) * size.x,
                              origin.y + (0.5f - 0.5f * XMVectorGetY(points[i]) / w) * size.y};
            depth += XMVectorGetZ(points[i]) / w;
        }
        for (unsigned i = 0; i < count; ++i)
        {
            const auto& a = face.Points[i];
            const auto& b = face.Points[(i + 1) % count];
            area += a.x * b.y - a.y * b.x;
        }
        if (std::abs(area) < 0.01f)
        {
            return false;
        }
        if (area < 0)
        {
            std::reverse(face.Points.begin(), face.Points.begin() + count);
        }
        face.Count = count;
        face.Depth = depth / count;
        face.Shade = triangle.Shade;
        return true;
    }
}
