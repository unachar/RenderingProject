#include "../source/editor/sequencertrackindex.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <random>
#include <vector>

namespace
{
constexpr uint32_t Invalid = std::numeric_limits<uint32_t>::max();
struct Track
{
    uint32_t Target;
    int Property;
};
using Entry = std::array<int64_t, 3>;

std::vector<Entry> Legacy(const std::vector<Track>& tracks, size_t& visits)
{
    std::vector<uint32_t> objects;
    std::vector<Entry> output;
    for (auto t : tracks)
        if (t.Target != Invalid && std::find(objects.begin(), objects.end(), t.Target) == objects.end())
            objects.push_back(t.Target);
    for (uint32_t entity : objects)
        for (int pass = 0; pass < 3; ++pass)
            for (size_t i = 0; i < tracks.size(); ++i)
            {
                ++visits;
                if (tracks[i].Target == entity && tracks[i].Property % 3 == pass)
                    output.push_back({entity, pass, static_cast<int64_t>(i)});
            }
    return output;
}

void Check(SequencerTrackIndex<Invalid>& index, const std::vector<Track>& tracks, size_t& oldVisits, size_t& newVisits)
{
    index.Refresh(tracks);
    std::vector<Entry> actual;
    for (const auto& group : index.Groups())
        for (int pass = 0; pass < 3; ++pass)
            for (int i = group.First; i >= 0; i = index.Next(i))
            {
                ++newVisits;
                assert(static_cast<size_t>(i) < tracks.size());
                if (tracks[i].Property % 3 == pass)
                    actual.push_back({group.Target, pass, i});
            }
    assert(actual == Legacy(tracks, oldVisits));
}
}

int main()
{
    SequencerTrackIndex<Invalid> index;
    size_t before = 0, after = 0;
    auto check = [&](const std::vector<Track>& tracks) { Check(index, tracks, before, after); };
    SequencerTrackIndex<0> zeroInvalid;
    zeroInvalid.Refresh(std::vector<Track>{{0, 0}, {Invalid, 0}, {0, 1}});
    assert(zeroInvalid.Groups().size() == 1 && zeroInvalid.Groups()[0].Target == Invalid);
    check({});
    check({{Invalid, 1}, {Invalid, 3}});
    std::vector<Track> tracks{{17, 2}, {Invalid - 1, 7}, {17, 3}, {Invalid, 0}, {0, 0}};
    check(tracks);
    tracks[0].Property = 9; // Same targets, different group order within the UI.
    check(tracks);
    tracks[0].Target = 0;
    check(tracks);
    std::reverse(tracks.begin(), tracks.end());
    check(tracks);
    std::mt19937 rng(73451);
    for (int step = 0; step < 600; ++step)
    {
        const uint32_t id = rng() % 9 == 0 ? Invalid : rng() % 35;
        switch (rng() % 6)
        {
            case 0: if (!tracks.empty()) tracks.erase(tracks.begin() + rng() % tracks.size()); break;
            case 1: if (!tracks.empty()) tracks[rng() % tracks.size()].Target = id; break;
            case 2: if (!tracks.empty()) tracks[rng() % tracks.size()].Property = rng() % 17; break;
            case 3: std::shuffle(tracks.begin(), tracks.end(), rng); break;
            default: tracks.push_back({id, static_cast<int>(rng() % 17)}); break;
        }
        check(tracks);
        check(tracks);
    }

    tracks.clear();
    for (int i = 0; i < 2048; ++i) tracks.push_back({static_cast<uint32_t>(i % 256), i % 13});
    check(tracks);
    before = after = 0;
    check(tracks);
    assert(before == 3u * 2048u * 256u && after == 3u * 2048u);
    std::printf("PASS: 1208 row-group comparisons; 2048 tracks / 256 targets: %zu -> %zu category visits (plus 2048 target comparisons).\n", before, after);
}
