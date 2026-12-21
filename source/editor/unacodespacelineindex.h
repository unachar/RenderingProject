#pragma once
#include <algorithm>
#include <cstddef>
#include <string_view>
#include <vector>

namespace Una::CodeSpace
{
    // unchangedBytes is a verified byte prefix of the previously indexed document; pass 0 on reload.
    inline void UpdateLineOffsets(std::string_view text, std::size_t unchangedBytes,
                                  std::vector<std::size_t>& starts)
    {
        if (starts.empty() || unchangedBytes > text.size())
            unchangedBytes = 0;

        if (unchangedBytes == 0)
        {
            starts.clear();
            starts.push_back(0);
        }
        else
        {
            // A start exactly at the boundary was produced by the preceding (unchanged) LF.
            starts.erase(std::upper_bound(starts.begin(), starts.end(), unchangedBytes), starts.end());
        }
        for (std::size_t i = unchangedBytes; i < text.size(); ++i)
            if (text[i] == '\n')
                starts.push_back(i + 1);
    }
}
