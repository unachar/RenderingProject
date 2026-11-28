#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace Science
{
    // 8×8×8 セルのブリック単位で確保する疎な 3 次元場（Sparse Grid）。
    // 値のある領域（雲・煙・炎など）だけメモリを使い、書いていないセルは背景値を返す。
    class SparseField
    {
    public:
        static constexpr int BrickSize = 8;

        SparseField(int sizeX, int sizeY, int sizeZ, float background)
            : m_SizeX(sizeX), m_SizeY(sizeY), m_SizeZ(sizeZ), m_Background(background),
              m_BricksX((sizeX + BrickSize - 1) / BrickSize), m_BricksY((sizeY + BrickSize - 1) / BrickSize),
              m_BricksZ((sizeZ + BrickSize - 1) / BrickSize),
              m_Table(static_cast<size_t>(m_BricksX) * m_BricksY * m_BricksZ, -1)
        {
        }

        float Get(int x, int y, int z) const
        {
            const int32_t brick = m_Table[BrickIndex(x, y, z)];
            return brick < 0 ? m_Background : (*m_Bricks[static_cast<size_t>(brick)])[LocalIndex(x, y, z)];
        }

        void Set(int x, int y, int z, float value)
        {
            int32_t& brick = m_Table[BrickIndex(x, y, z)];
            if (brick < 0)
            {
                if (value == m_Background)
                {
                    return; // 背景値を書くだけならブリックを作らない
                }
                brick = static_cast<int32_t>(m_Bricks.size());
                auto storage = std::make_unique<Brick>();
                storage->fill(m_Background);
                m_Bricks.push_back(std::move(storage));
            }
            (*m_Bricks[static_cast<size_t>(brick)])[LocalIndex(x, y, z)] = value;
        }

        size_t AllocatedBricks() const
        {
            return m_Bricks.size();
        }
        size_t MemoryBytes() const
        {
            return m_Table.size() * sizeof(int32_t) + m_Bricks.size() * sizeof(Brick);
        }

    private:
        using Brick = std::array<float, BrickSize * BrickSize * BrickSize>;

        size_t BrickIndex(int x, int y, int z) const
        {
            return (static_cast<size_t>(z / BrickSize) * m_BricksY + y / BrickSize) * m_BricksX + x / BrickSize;
        }
        static size_t LocalIndex(int x, int y, int z)
        {
            return (static_cast<size_t>(z % BrickSize) * BrickSize + y % BrickSize) * BrickSize + x % BrickSize;
        }

        int m_SizeX, m_SizeY, m_SizeZ;
        float m_Background;
        int m_BricksX, m_BricksY, m_BricksZ;
        std::vector<int32_t> m_Table;
        std::vector<std::unique_ptr<Brick>> m_Bricks;
    };
}
