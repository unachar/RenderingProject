#pragma once

#include <bitset>
#include <unordered_set>

namespace AnimationLod
{
    inline constexpr unsigned Full = 1, Half = 2, Coarse = 4;
    static_assert(Coarse % Full == 0 && Coarse % Half == 0);

    class SharedPoses
    {
        // Model IDs are usually small, sequential indices assigned by ModelManager. Keep the
        // fallback sparse: long-lived sessions can produce high IDs even with very few actors.
        std::bitset<1024> common;
        std::unordered_set<int> overflow;

      public:
        void BeginFrame()
        {
            common.reset();
            overflow.clear();
        }

        bool Contains(int model) const
        {
            const auto slot = static_cast<unsigned>(model);
            return slot < common.size() ? common[slot] : overflow.contains(model);
        }

        void Mark(int model)
        {
            const auto slot = static_cast<unsigned>(model);
            if (slot < common.size())
                common.set(slot);
            else
                overflow.insert(model);
        }
    };
}
