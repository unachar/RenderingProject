#pragma once

#include <algorithm>
#include <cmath>
#include <string_view>
#include <vector>

namespace Science
{
    // 等間隔格子上の 3 次元スカラー場。x と z は周期境界、y（鉛直）は端の値を延長する。
    // Offset は格子点の位置をセル幅単位で表す（セル中心は 0.5、x 面上の速度なら x だけ 0）。
    // 物理量の単位は Unit に記録し、値は常に SI 単位で保持する。
    class ScientificField
    {
    public:
        ScientificField() = default;
        ScientificField(std::string_view name, std::string_view unit, int sizeX, int sizeY, int sizeZ, float offsetX,
                        float offsetY, float offsetZ)
            : m_Name(name), m_Unit(unit), m_SizeX(sizeX), m_SizeY(sizeY), m_SizeZ(sizeZ), m_OffsetX(offsetX),
              m_OffsetY(offsetY), m_OffsetZ(offsetZ), m_Values(static_cast<size_t>(sizeX) * sizeY * sizeZ, 0.0f)
        {
        }

        int SizeX() const
        {
            return m_SizeX;
        }
        int SizeY() const
        {
            return m_SizeY;
        }
        int SizeZ() const
        {
            return m_SizeZ;
        }
        std::string_view Name() const
        {
            return m_Name;
        }
        std::string_view Unit() const
        {
            return m_Unit;
        }

        size_t Index(int x, int y, int z) const
        {
            return (static_cast<size_t>(z) * m_SizeY + y) * m_SizeX + x;
        }
        float& At(int x, int y, int z)
        {
            return m_Values[Index(x, y, z)];
        }
        float At(int x, int y, int z) const
        {
            return m_Values[Index(x, y, z)];
        }
        // x と z を周期的に折り返して読む。
        float AtWrapped(int x, int y, int z) const
        {
            return m_Values[Index(Wrap(x, m_SizeX), std::clamp(y, 0, m_SizeY - 1), Wrap(z, m_SizeZ))];
        }
        std::vector<float>& Values()
        {
            return m_Values;
        }
        const std::vector<float>& Values() const
        {
            return m_Values;
        }
        void Fill(float value)
        {
            std::fill(m_Values.begin(), m_Values.end(), value);
        }

        // 位置（セル幅単位）での三線形補間。補間は隣接値の凸結合なので、値の範囲を超えない。
        float Sample(float gridX, float gridY, float gridZ) const
        {
            const float x = gridX - m_OffsetX;
            const float y = std::clamp(gridY - m_OffsetY, 0.0f, static_cast<float>(m_SizeY - 1));
            const float z = gridZ - m_OffsetZ;
            const float floorX = std::floor(x);
            const float floorY = std::min(std::floor(y), static_cast<float>(std::max(m_SizeY - 2, 0)));
            const float floorZ = std::floor(z);
            const float fx = x - floorX;
            const float fy = m_SizeY > 1 ? y - floorY : 0.0f;
            const float fz = z - floorZ;
            const int x0 = Wrap(static_cast<int>(floorX), m_SizeX);
            const int x1 = Wrap(x0 + 1, m_SizeX);
            const int y0 = static_cast<int>(floorY);
            const int y1 = std::min(y0 + 1, m_SizeY - 1);
            const int z0 = Wrap(static_cast<int>(floorZ), m_SizeZ);
            const int z1 = Wrap(z0 + 1, m_SizeZ);
            const auto lerp = [](float a, float b, float t) {
                return a + (b - a) * t;
            };
            const float bottom = lerp(lerp(At(x0, y0, z0), At(x1, y0, z0), fx), lerp(At(x0, y0, z1), At(x1, y0, z1), fx), fz);
            const float top = lerp(lerp(At(x0, y1, z0), At(x1, y1, z0), fx), lerp(At(x0, y1, z1), At(x1, y1, z1), fx), fz);
            return lerp(bottom, top, fy);
        }

        static int Wrap(int value, int size)
        {
            const int wrapped = value % size;
            return wrapped < 0 ? wrapped + size : wrapped;
        }

    private:
        std::string_view m_Name;
        std::string_view m_Unit;
        int m_SizeX = 0;
        int m_SizeY = 0;
        int m_SizeZ = 0;
        float m_OffsetX = 0.5f;
        float m_OffsetY = 0.5f;
        float m_OffsetZ = 0.5f;
        std::vector<float> m_Values;
    };
}
