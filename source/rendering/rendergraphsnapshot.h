#pragma once
// 実行された RenderGraph の写し。描画 API に依存しないので、表示（editor/rendergraphview.cpp）は単独で試せる
#include <cstdint>
#include <string>
#include <vector>

struct RenderGraphSnapshot
{
    struct Use
    {
        uint32_t Resource = 0;
        bool Reads = false, Writes = false;
        std::string State;
    };
    struct Pass
    {
        std::string Name;
        bool Compute = false, Culled = false;
        uint32_t Barriers = 0;
        std::vector<Use> Uses;
    };
    struct Resource
    {
        std::string Name;
        bool Transient = false;
        uint32_t First = UINT32_MAX, Last = 0; // 使うパスの範囲（パス番号）。未使用なら First > Last
        uint64_t Bytes = 0;                    // 取得できないとき（論理リソース）は 0
    };
    std::string Name;
    std::vector<Pass> Passes;
    std::vector<Resource> Resources;
    uint32_t FinalBarriers = 0;
    uint64_t TransientBytes = 0, SavedBytes = 0;

    uint32_t Barriers() const
    {
        uint32_t total = FinalBarriers;
        for (const auto& pass : Passes)
        {
            total += pass.Barriers;
        }
        return total;
    }
};
