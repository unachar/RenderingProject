#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

namespace MaterialGraphSpecialization::Priority
{
    struct Candidate
    {
        std::uint32_t Material = 0;
        std::uint64_t Key = 0;
        std::uint64_t ValueKey = 0;
        bool ValuesStable = false;
        std::uint64_t DetailKey = 0;
        std::uint64_t DetailValueKey = 0;
        bool DetailValuesStable = false;
        std::uint32_t Features = 0xffffffffu;
        std::uint32_t InstructionCount = 0;
    };

    // 描画経路で使用中の候補だけを対象にする。画面占有率は不明なので、
    // VM の命令取り出し回数（表面＋変位細部）を専用化で省ける仕事量の目安にする。
    // 枠内なら従来順のまま。枠外も残し、未完成の PSO や同じ区画を共有する場合に備える。
    template<class ProgramMap>
    void Order(std::vector<Candidate>& candidates, std::size_t maximum, std::mutex& mutex, const ProgramMap& programs)
    {
        if (maximum == 0 || candidates.size() <= maximum)
            return;

        {
            std::lock_guard lock(mutex);
            const auto count = [&](std::uint64_t key)
            {
                if (!key)
                    return 0u;
                const auto found = programs.find(key);
                return found == programs.end() ? 0u : found->second.InstructionCount;
            };
            for (auto& candidate : candidates)
                candidate.InstructionCount = count(candidate.Key) + count(candidate.DetailKey);
        }
        // ワーカーを止めずに並べ替える。同コスト時は登録順に左右されないようにする。
        std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
        {
            if (a.InstructionCount != b.InstructionCount)
                return a.InstructionCount > b.InstructionCount;
            return a.Material < b.Material;
        });
    }
} // namespace MaterialGraphSpecialization::Priority
