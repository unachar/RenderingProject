// cl /std:c++20 /EHsc /utf-8 /W4 /WX tools/material_graph_priority_test.cpp
#include "../source/rendering/materialgraphpriority.h"
#include <cstdio>
#include <unordered_map>

using namespace MaterialGraphSpecialization::Priority;

int main()
{
    struct Program
    {
        std::uint32_t InstructionCount;
    };
    std::mutex mutex;
    std::unordered_map<std::uint64_t, Program> programs{{1, {3}}, {2, {26}}, {3, {29}}, {4, {81}}};
    const std::vector<Candidate> input{
        {.Material = 1, .Key = 99},                       // already evicted
        {.Material = 2, .Key = 1},                        // small surface
        {.Material = 3, .DetailKey = 2},                  // detail only
        {.Material = 5, .Key = 3},                        // tie with #4
        {.Material = 4, .Key = 2, .DetailKey = 1},
        {.Material = 6, .Key = 4},                        // largest, still compiling
    };
    auto candidates = input;
    Order(candidates, 2, mutex, programs);
    if (candidates.size() != input.size() || programs.size() != 4)
        return 1;
    const std::uint32_t expected[]{6, 4, 5, 3, 2, 1};
    for (std::size_t i = 0; i < input.size(); ++i)
        if (candidates[i].Material != expected[i])
            return 2;
    // Pending PSOs must not consume a slot or hide a ready lower-priority material.
    std::vector<std::uint32_t> ready;
    for (const auto& candidate : candidates)
        if (candidate.Material != 6 && ready.size() < 2)
            ready.push_back(candidate.Material);
    if (ready != std::vector<std::uint32_t>{4, 5})
        return 3;
    std::reverse(candidates.begin(), candidates.end());
    Order(candidates, 1, mutex, programs);
    for (std::size_t i = 0; i < input.size(); ++i)
        if (candidates[i].Material != expected[i])
            return 4;
    // When there is room or no budget, avoid all scoring work.
    for (std::size_t budget : {std::size_t{0}, input.size(), input.size() + 1})
    {
        candidates = input;
        Order(candidates, budget, mutex, programs);
        for (std::size_t i = 0; i < input.size(); ++i)
            if (candidates[i].Material != input[i].Material || candidates[i].InstructionCount != 0)
                return 5;
    }
    std::puts("material_graph_priority_test: PASS");
}
