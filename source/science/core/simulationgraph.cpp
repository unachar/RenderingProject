#include "simulationgraph.h"

#include <algorithm>

namespace Science
{
    void SimulationGraph::AddNode(std::string_view name, std::vector<std::string> dependencies)
    {
        for (Node& node : m_Nodes)
        {
            if (node.Name == name)
            {
                node.Dependencies = std::move(dependencies);
                return;
            }
        }
        m_Nodes.push_back({std::string(name), std::move(dependencies)});
    }

    bool SimulationGraph::Contains(std::string_view name) const
    {
        return std::any_of(m_Nodes.begin(), m_Nodes.end(), [&](const Node& node) {
            return node.Name == name;
        });
    }

    std::vector<size_t> SimulationGraph::ResolveOrder(std::string* error) const
    {
        const auto findNode = [&](const std::string& name) -> size_t {
            for (size_t index = 0; index < m_Nodes.size(); ++index)
            {
                if (m_Nodes[index].Name == name)
                {
                    return index;
                }
            }
            return m_Nodes.size();
        };

        // Kahn 法。登録順を保ったまま、依存先が全て済んだノードから並べる。
        std::vector<int> remainingDependencies(m_Nodes.size(), 0);
        for (size_t index = 0; index < m_Nodes.size(); ++index)
        {
            for (const std::string& dependency : m_Nodes[index].Dependencies)
            {
                if (findNode(dependency) == m_Nodes.size())
                {
                    if (error)
                    {
                        *error = m_Nodes[index].Name + " の依存先 " + dependency + " が登録されていません";
                    }
                    return {};
                }
                ++remainingDependencies[index];
            }
        }

        std::vector<size_t> order;
        std::vector<bool> placed(m_Nodes.size(), false);
        while (order.size() < m_Nodes.size())
        {
            bool progressed = false;
            for (size_t index = 0; index < m_Nodes.size(); ++index)
            {
                if (placed[index] || remainingDependencies[index] > 0)
                {
                    continue;
                }
                placed[index] = true;
                order.push_back(index);
                progressed = true;
                for (size_t other = 0; other < m_Nodes.size(); ++other)
                {
                    const auto& dependencies = m_Nodes[other].Dependencies;
                    remainingDependencies[other] -=
                        static_cast<int>(std::count(dependencies.begin(), dependencies.end(), m_Nodes[index].Name));
                }
            }
            if (!progressed)
            {
                if (error)
                {
                    *error = "シミュレーショングラフに循環依存があります";
                }
                return {};
            }
        }
        return order;
    }
}
