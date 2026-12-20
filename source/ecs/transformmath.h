#pragma once
#include <DirectXMath.h>
#include <algorithm>
#include <cmath>

// ワールド行列の共通実装。
// 従来の Scaling * RotationX * RotationY * RotationZ * Translation（行列生成5回＋4x4乗算4回）と
// 同じ回転順（X→Y→Z、行ベクトル）を、sin/cos 3組からの解析式で直接組み立てる。
// 以前は同じ式が TransformSystem / Light / Sun / エディター / 物理 の5か所に重複していた。
namespace TransformMath
{
    inline DirectX::XMMATRIX RotationXYZ(const DirectX::XMFLOAT3& rotation)
    {
        float sx;
        float cx;
        float sy;
        float cy;
        float sz;
        float cz;
        DirectX::XMScalarSinCos(&sx, &cx, rotation.x);
        DirectX::XMScalarSinCos(&sy, &cy, rotation.y);
        DirectX::XMScalarSinCos(&sz, &cz, rotation.z);
        const float sxsy = sx * sy;
        const float cxsy = cx * sy;
        return DirectX::XMMATRIX(cy * cz, cy * sz, -sy, 0.0f, sxsy * cz - cx * sz, sxsy * sz + cx * cz, sx * cy, 0.0f,
                                 cxsy * cz + sx * sz, cxsy * sz - sx * cz, cx * cy, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f);
    }

    inline DirectX::XMMATRIX World(const DirectX::XMFLOAT3& position, const DirectX::XMFLOAT3& rotation,
                                   const DirectX::XMFLOAT3& scale)
    {
        DirectX::XMMATRIX m = RotationXYZ(rotation);
        m.r[0] = DirectX::XMVectorScale(m.r[0], scale.x);
        m.r[1] = DirectX::XMVectorScale(m.r[1], scale.y);
        m.r[2] = DirectX::XMVectorScale(m.r[2], scale.z);
        m.r[3] = DirectX::XMVectorSet(position.x, position.y, position.z, 1.0f);
        return m;
    }

    inline DirectX::XMMATRIX RotationTranslation(const DirectX::XMFLOAT3& rotation, const DirectX::XMFLOAT3& position)
    {
        DirectX::XMMATRIX m = RotationXYZ(rotation);
        m.r[3] = DirectX::XMVectorSet(position.x, position.y, position.z, 1.0f);
        return m;
    }

    inline bool Same(const DirectX::XMFLOAT3& left, const DirectX::XMFLOAT3& right)
    {
        return left.x == right.x && left.y == right.y && left.z == right.z;
    }

    template <typename TransformT> inline DirectX::XMMATRIX World(const TransformT& transform)
    {
        if constexpr (requires { transform.HasAffineWorld; })
        {
            if (transform.HasAffineWorld && Same(transform.Position, transform.AffinePosition) &&
                Same(transform.Rotation, transform.AffineRotation) && Same(transform.Scale, transform.AffineScale))
            {
                return DirectX::XMLoadFloat4x4(&transform.WorldMatrix);
            }
        }
        return World(transform.Position, transform.Rotation, transform.Scale);
    }

    inline float SanitizeZero(float value) noexcept
    {
        if (value == 0.0f)
        {
            return 0.0f;
        }
        return value;
    }

    inline DirectX::XMFLOAT3 SanitizeFloat3(DirectX::XMFLOAT3 value) noexcept
    {
        return {SanitizeZero(value.x), SanitizeZero(value.y), SanitizeZero(value.z)};
    }

    inline DirectX::XMMATRIX CleanAffineLastColumn(DirectX::FXMMATRIX matrix) noexcept
    {
        DirectX::XMFLOAT4X4 values{};
        DirectX::XMStoreFloat4x4(&values, matrix);
        values._14 = 0.0f;
        values._24 = 0.0f;
        values._34 = 0.0f;
        values._44 = 1.0f;
        return DirectX::XMLoadFloat4x4(&values);
    }

    inline bool HasShear(DirectX::FXMMATRIX world) noexcept
    {
        DirectX::XMFLOAT4X4 m{};
        DirectX::XMStoreFloat4x4(&m, world);
        const double len0 = std::hypot(double(m._11), double(m._12), double(m._13));
        const double len1 = std::hypot(double(m._21), double(m._22), double(m._23));
        const double len2 = std::hypot(double(m._31), double(m._32), double(m._33));
        if (!(len0 > 1e-7 && len1 > 1e-7 && len2 > 1e-7))
        {
            return true;
        }
        const double dot01 = (double(m._11) * m._21 + double(m._12) * m._22 + double(m._13) * m._23) / (len0 * len1);
        const double dot12 = (double(m._21) * m._31 + double(m._22) * m._32 + double(m._23) * m._33) / (len1 * len2);
        const double dot20 = (double(m._31) * m._11 + double(m._32) * m._12 + double(m._33) * m._13) / (len2 * len0);
        constexpr double shearEpsilon = 1e-4;
        return std::abs(dot01) > shearEpsilon || std::abs(dot12) > shearEpsilon || std::abs(dot20) > shearEpsilon;
    }

    template <typename TransformT> inline bool IsShearedTransform(const TransformT& transform) noexcept
    {
        if constexpr (requires { transform.HasAffineWorld; })
        {
            if (transform.HasAffineWorld && Same(transform.Position, transform.AffinePosition) &&
                Same(transform.Rotation, transform.AffineRotation) && Same(transform.Scale, transform.AffineScale))
            {
                return HasShear(DirectX::XMLoadFloat4x4(&transform.WorldMatrix));
            }
        }
        return false;
    }

    // Computes world * inv(before) * after in double precision to avoid FP32 drift at large scales (e.g. 10,000+).
    inline DirectX::XMMATRIX ApplyAffineDeltaDouble(DirectX::FXMMATRIX currentWorld, DirectX::CXMMATRIX beforeWorld,
                                                    DirectX::CXMMATRIX afterWorld) noexcept
    {
        DirectX::XMFLOAT4X4 curF{};
        DirectX::XMFLOAT4X4 befF{};
        DirectX::XMFLOAT4X4 aftF{};
        DirectX::XMStoreFloat4x4(&curF, currentWorld);
        DirectX::XMStoreFloat4x4(&befF, beforeWorld);
        DirectX::XMStoreFloat4x4(&aftF, afterWorld);

        // Invert the 3x3 linear part of beforeWorld in double precision.
        const double a00 = double(befF._11), a01 = double(befF._12), a02 = double(befF._13);
        const double a10 = double(befF._21), a11 = double(befF._22), a12 = double(befF._23);
        const double a20 = double(befF._31), a21 = double(befF._32), a22 = double(befF._33);

        const double c00 = a11 * a22 - a12 * a21;
        const double c01 = a12 * a20 - a10 * a22;
        const double c02 = a10 * a21 - a11 * a20;
        const double det = a00 * c00 + a01 * c01 + a02 * c02;
        if (!(std::abs(det) > 1e-18))
        {
            return CleanAffineLastColumn(currentWorld);
        }
        const double invDet = 1.0 / det;

        double invB[4][4]{};
        invB[0][0] = c00 * invDet;
        invB[0][1] = (a02 * a21 - a01 * a22) * invDet;
        invB[0][2] = (a01 * a12 - a02 * a11) * invDet;
        invB[1][0] = c01 * invDet;
        invB[1][1] = (a00 * a22 - a02 * a20) * invDet;
        invB[1][2] = (a02 * a10 - a00 * a12) * invDet;
        invB[2][0] = c02 * invDet;
        invB[2][1] = (a01 * a20 - a00 * a21) * invDet;
        invB[2][2] = (a00 * a11 - a01 * a10) * invDet;

        const double bx = double(befF._41);
        const double by = double(befF._42);
        const double bz = double(befF._43);
        invB[3][0] = -(bx * invB[0][0] + by * invB[1][0] + bz * invB[2][0]);
        invB[3][1] = -(bx * invB[0][1] + by * invB[1][1] + bz * invB[2][1]);
        invB[3][2] = -(bx * invB[0][2] + by * invB[1][2] + bz * invB[2][2]);
        invB[3][3] = 1.0;

        auto loadAffine = [](const DirectX::XMFLOAT4X4& src, double (&dst)[4][4])
        {
            for (int r = 0; r < 4; ++r)
            {
                for (int c = 0; c < 3; ++c)
                {
                    dst[r][c] = double(src.m[r][c]);
                }
                if (r == 3)
                {
                    dst[r][3] = 1.0;
                }
                else
                {
                    dst[r][3] = 0.0;
                }
            }
        };
        auto mul4 = [](const double (&lhs)[4][4], const double (&rhs)[4][4], double (&out)[4][4])
        {
            for (int r = 0; r < 4; ++r)
            {
                for (int c = 0; c < 4; ++c)
                {
                    double sum = 0.0;
                    for (int k = 0; k < 4; ++k)
                    {
                        sum += lhs[r][k] * rhs[k][c];
                    }
                    out[r][c] = sum;
                }
            }
        };

        double curD[4][4]{};
        double aftD[4][4]{};
        loadAffine(curF, curD);
        loadAffine(aftF, aftD);

        double deltaD[4][4]{};
        double resD[4][4]{};
        mul4(invB, aftD, deltaD);
        mul4(curD, deltaD, resD);

        DirectX::XMFLOAT4X4 outF{};
        for (int r = 0; r < 4; ++r)
        {
            for (int c = 0; c < 3; ++c)
            {
                outF.m[r][c] = SanitizeZero(static_cast<float>(resD[r][c]));
            }
            if (r == 3)
            {
                outF.m[r][3] = 1.0f;
            }
            else
            {
                outF.m[r][3] = 0.0f;
            }
        }
        return DirectX::XMLoadFloat4x4(&outF);
    }

    template <typename TransformT> bool SetWorld(TransformT& transform, DirectX::FXMMATRIX worldInput)
    {
        using namespace DirectX;
        const XMMATRIX world = CleanAffineLastColumn(worldInput);
        const bool isSheared = HasShear(world);
        XMVECTOR scale;
        XMVECTOR quaternion;
        XMVECTOR position;
        if (!isSheared)
        {
            XMFLOAT4X4 m{};
            XMStoreFloat4x4(&m, world);
            const double lenX = std::hypot(double(m._11), double(m._12), double(m._13));
            const double lenY = std::hypot(double(m._21), double(m._22), double(m._23));
            const double lenZ = std::hypot(double(m._31), double(m._32), double(m._33));
            if (!(lenX > 1e-7 && lenY > 1e-7 && lenZ > 1e-7))
            {
                return false;
            }
            const double rx0 = double(m._11) / lenX, rx1 = double(m._12) / lenX, rx2 = double(m._13) / lenX;
            const double ry0 = double(m._21) / lenY, ry1 = double(m._22) / lenY, ry2 = double(m._23) / lenY;
            const double rz0 = double(m._31) / lenZ, rz1 = double(m._32) / lenZ, rz2 = double(m._33) / lenZ;
            const double det = rx0 * (ry1 * rz2 - ry2 * rz1) - rx1 * (ry0 * rz2 - ry2 * rz0) + rx2 * (ry0 * rz1 - ry1 * rz0);
            double signedLenZ = lenZ;
            double rotZ0 = rz0;
            double rotZ1 = rz1;
            double rotZ2 = rz2;
            if (det < 0.0)
            {
                signedLenZ = -lenZ;
                rotZ0 = -rz0;
                rotZ1 = -rz1;
                rotZ2 = -rz2;
            }
            const double horizontal = std::hypot(rx0, rx1);
            const double pitch = std::atan2(-rx2, horizontal);
            if (horizontal > 1e-5)
            {
                transform.Rotation = SanitizeFloat3(
                    {static_cast<float>(std::atan2(ry2, rotZ2)), static_cast<float>(pitch),
                     static_cast<float>(std::atan2(rx1, rx0))});
            }
            else
            {
                transform.Rotation = SanitizeFloat3(
                    {static_cast<float>(std::atan2(-rotZ1, ry1)), static_cast<float>(pitch), 0.0f});
            }
            transform.Scale = SanitizeFloat3(
                {static_cast<float>(lenX), static_cast<float>(lenY), static_cast<float>(signedLenZ)});
            transform.Position = SanitizeFloat3({m._41, m._42, m._43});
            XMStoreFloat4x4(&transform.WorldMatrix, world);
            if constexpr (requires { transform.HasAffineWorld; })
            {
                transform.HasAffineWorld = false;
                transform.AffinePosition = transform.Position;
                transform.AffineRotation = transform.Rotation;
                transform.AffineScale = transform.Scale;
            }
            transform.IsDirty = true;
            return true;
        }
        if (!XMMatrixDecompose(&scale, &quaternion, &position, world))
        {
            // TRS cannot describe shear. Keep the exact affine matrix for rendering,
            // and expose an orthogonal frame to tools that require Euler angles.
            const float scaleX = XMVectorGetX(XMVector3Length(world.r[0]));
            if (scaleX < 0.0000001f)
            {
                return false;
            }
            const XMVECTOR axisX = XMVectorScale(world.r[0], 1.0f / scaleX);
            const XMVECTOR projectedY =
                XMVectorSubtract(world.r[1], XMVectorMultiply(axisX, XMVector3Dot(world.r[1], axisX)));
            const float scaleY = XMVectorGetX(XMVector3Length(projectedY));
            if (scaleY < 0.0000001f)
            {
                return false;
            }
            const XMVECTOR axisY = XMVectorScale(projectedY, 1.0f / scaleY);
            const XMVECTOR axisZ = XMVector3Cross(axisX, axisY);
            const float scaleZ = XMVectorGetX(XMVector3Dot(world.r[2], axisZ));
            if (std::abs(scaleZ) < 0.0000001f)
            {
                return false;
            }
            scale = XMVectorSet(scaleX, scaleY, scaleZ, 0);
            position = world.r[3];
            quaternion = XMQuaternionRotationMatrix(XMMATRIX(axisX, axisY, axisZ, XMVectorSet(0, 0, 0, 1)));
        }
        XMFLOAT4X4 rotation;
        XMStoreFloat4x4(&rotation, XMMatrixRotationQuaternion(quaternion));
        const float horizontal = std::hypot(rotation._11, rotation._12);
        const float pitch = std::atan2(-rotation._13, horizontal);
        if (horizontal > 0.00001f)
        {
            transform.Rotation = SanitizeFloat3(
                {std::atan2(rotation._23, rotation._33), pitch, std::atan2(rotation._12, rotation._11)});
        }
        else
        {
            transform.Rotation = SanitizeFloat3({std::atan2(-rotation._32, rotation._22), pitch, 0.0f});
        }
        XMStoreFloat3(&transform.Scale, scale);
        XMStoreFloat3(&transform.Position, position);
        transform.Scale = SanitizeFloat3(transform.Scale);
        transform.Position = SanitizeFloat3(transform.Position);
        XMStoreFloat4x4(&transform.WorldMatrix, world);
        if constexpr (requires { transform.HasAffineWorld; })
        {
            transform.HasAffineWorld = true;
            transform.AffinePosition = transform.Position;
            transform.AffineRotation = transform.Rotation;
            transform.AffineScale = transform.Scale;
        }
        transform.IsDirty = true;
        return true;
    }

    template <typename TransformT>
    bool InheritParent(TransformT& transform, DirectX::FXMMATRIX previousParent, DirectX::CXMMATRIX parent)
    {
        using namespace DirectX;
        if (std::abs(XMVectorGetX(XMMatrixDeterminant(previousParent))) < 0.0000001f)
        {
            return false;
        }
        return SetWorld(transform, ApplyAffineDeltaDouble(World(transform), previousParent, parent));
    }
} // 名前空間 TransformMath の終わり。
