#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace Science
{
    // 現象（ソルバー）間の依存関係。依存先が先に更新されるよう、トポロジカル順を求める。
    // 例：大気の基本場 → 雲の力学 → 雲の光学
    class SimulationGraph
    {
    public:
        struct Node
        {
            std::string Name;
            std::vector<std::string> Dependencies;
        };

        // 同名のノードは依存関係を置き換える。
        void AddNode(std::string_view name, std::vector<std::string> dependencies = {});
        bool Contains(std::string_view name) const;
        const std::vector<Node>& Nodes() const
        {
            return m_Nodes;
        }

        // 依存先が先になる順でノード番号を返す。循環や未登録の依存先がある場合は空を返し、理由を error に書く。
        std::vector<size_t> ResolveOrder(std::string* error = nullptr) const;

    private:
        std::vector<Node> m_Nodes;
    };
}
