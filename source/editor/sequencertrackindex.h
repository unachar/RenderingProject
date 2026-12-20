#pragma once
#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

// Only track-to-object membership is cached, never row labels, track properties, or ECS state.
template <std::uint32_t Invalid> class SequencerTrackIndex
{
  public:
    struct Group
    {
        std::uint32_t Target;
        int First;
        int Last;
    };

    template <class Tracks> void Refresh(const Tracks& tracks)
    {
        if (m_Targets.size() == tracks.size())
        {
            std::size_t i = 0;
            while (i < tracks.size() && m_Targets[i] == tracks[i].Target)
                ++i;
            if (i == tracks.size())
                return;
        }
        m_Targets.resize(tracks.size());
        m_Next.assign(tracks.size(), -1);
        m_Groups.clear();
        std::unordered_map<std::uint32_t, std::size_t> byTarget;
        for (std::size_t i = 0; i < tracks.size(); ++i)
        {
            const auto target = tracks[i].Target;
            m_Targets[i] = target;
            if (target == Invalid)
                continue;
            const int track = static_cast<int>(i);
            const auto group = byTarget.try_emplace(target, m_Groups.size());
            if (group.second)
            {
                m_Groups.push_back({target, track, track});
            }
            else
            {
                auto& existing = m_Groups[group.first->second];
                m_Next[existing.Last] = track;
                existing.Last = track;
            }
        }
    }

    const std::vector<Group>& Groups() const { return m_Groups; }
    int Next(int track) const { return m_Next[track]; }

  private:
    std::vector<std::uint32_t> m_Targets;
    std::vector<int> m_Next;
    std::vector<Group> m_Groups;
};
