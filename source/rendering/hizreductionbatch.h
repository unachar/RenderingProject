#pragma once
#include <cstdint>

namespace HiZReduction
{
    struct Batch
    {
        std::uint32_t Mips;
        std::uint32_t IrregularMips;
    };

    // The first destination uses SRV reads and needs no alignment. Subsequent UAVs
    // are reduced from LDS. A rational odd-size footprint may cross a group boundary
    // unless the entire first destination belongs to one group.
    inline Batch PlanBatch(std::uint32_t width, std::uint32_t height, std::uint32_t remaining)
    {
        const bool singleGroup = width <= 8u && height <= 8u;
        Batch batch{1u, 0u};
        while (batch.Mips < 4u && batch.Mips < remaining)
        {
            if ((width & 1u) || (height & 1u))
            {
                if (!singleGroup)
                {
                    break;
                }
                batch.IrregularMips |= 1u << batch.Mips;
            }
            width = width > 1u ? width / 2u : 1u;
            height = height > 1u ? height / 2u : 1u;
            ++batch.Mips;
        }
        return batch;
    }
}
