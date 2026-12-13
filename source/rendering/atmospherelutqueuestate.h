#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

// A cached sky can outlive its original back-buffer frame: readers in later
// graphics frames extend the slot lifetime even though its LUT wasn't rebuilt.
template <std::size_t Frames>
struct AtmosphereLutQueueState
{
    void RecordSkySample(std::size_t slot, std::uint64_t submission)
    {
        SkyReaders[slot] = submission;
    }

    void RecordGraphicsBuild(bool writesSharedLuts, std::uint64_t submission)
    {
        LastGraphicsBuild = submission;
        if (writesSharedLuts)
        {
            LastSharedWrite = submission;
        }
    }

    bool CanBuildAsync(std::size_t slot, bool writesSharedLuts, std::uint64_t completed) const
    {
        return SkyReaders[slot] <= completed && LastSharedWrite <= completed &&
               (!writesSharedLuts || LastGraphicsBuild <= completed);
    }

  private:
    std::array<std::uint64_t, Frames> SkyReaders{};
    std::uint64_t LastSharedWrite = 0;
    std::uint64_t LastGraphicsBuild = 0;
};
