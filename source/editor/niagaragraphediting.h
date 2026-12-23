#pragma once
// Niagara のモジュールグラフの編集操作。ImGui に依存しないので tools/effects で検証できる
#include "../assets/materialgraph.h"
#include <algorithm>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace NiagaraGraphEditing
{
    struct Clip
    {
        std::vector<MaterialGraphNode> Nodes;
        std::vector<MaterialGraphLink> Links; // 両端が Nodes に含まれる線だけ
    };

    inline Clip Copy(const MaterialGraph& graph, std::span<const uint64_t> selection)
    {
        Clip clip;
        std::unordered_set<uint64_t> pins;
        for (const auto& node : graph.Nodes)
        {
            if (node.Kind == MaterialNodeKind::Output ||
                std::find(selection.begin(), selection.end(), node.Id) == selection.end())
            {
                continue;
            }
            clip.Nodes.push_back(node);
            pins.insert(node.OutputPin);
            pins.insert(node.InputPins.begin(), node.InputPins.end());
            pins.insert(node.SplitPins.begin(), node.SplitPins.end());
        }
        pins.erase(0);
        for (const auto& link : graph.Links)
        {
            if (pins.contains(link.SourcePin) && pins.contains(link.TargetPin))
            {
                clip.Links.push_back(link);
            }
        }
        return clip;
    }

    // clip の左上が (x, y) に来るように貼り付ける。失敗したらグラフは変えない。戻り値 = 追加したノード
    inline std::vector<uint64_t> Paste(MaterialGraph& graph, const Clip& clip, float x, float y, std::string& error)
    {
        if (clip.Nodes.empty())
        {
            return {};
        }
        float left = clip.Nodes[0].Position[0], top = clip.Nodes[0].Position[1];
        for (const auto& node : clip.Nodes)
        {
            left = (std::min)(left, node.Position[0]);
            top = (std::min)(top, node.Position[1]);
        }
        MaterialGraph result = graph;
        std::unordered_map<uint64_t, uint64_t> pins;
        std::vector<uint64_t> added;
        for (const auto& source : clip.Nodes)
        {
            const auto id = result.AddNode(source.Kind, x + source.Position[0] - left, y + source.Position[1] - top);
            auto* node = result.FindNode(id);
            if (!node)
            {
                error = "ノードの追加上限に達しました。";
                return {};
            }
            node->Name = source.Name;
            node->Value = source.Value;
            node->PinValues = source.PinValues;
            node->GroupSize = source.GroupSize;
            node->Comment = source.Comment;
            if (!source.SplitPins.empty() && node->SplitPins.empty())
            {
                std::string splitError;
                result.SplitOutput(id, splitError, static_cast<int>(source.SplitPins.size()));
                node = result.FindNode(id);
            }
            pins[source.OutputPin] = node->OutputPin;
            for (size_t i = 0; i < source.InputPins.size() && i < node->InputPins.size(); ++i)
            {
                pins[source.InputPins[i]] = node->InputPins[i];
            }
            for (size_t i = 0; i < source.SplitPins.size() && i < node->SplitPins.size(); ++i)
            {
                pins[source.SplitPins[i]] = node->SplitPins[i];
            }
            added.push_back(id);
        }
        for (const auto& link : clip.Links)
        {
            const auto from = pins.find(link.SourcePin), to = pins.find(link.TargetPin);
            if (from != pins.end() && to != pins.end() && !result.Connect(from->second, to->second, error))
            {
                return {};
            }
        }
        graph = std::move(result);
        return added;
    }

    // ピンから線を引いて追加したノードを、最初に合うピンへつなぐ
    inline bool Attach(MaterialGraph& graph, uint64_t node, uint64_t pin)
    {
        bool input = false;
        const auto* added = graph.FindNode(node);
        if (!added || !graph.FindPinNode(pin, &input))
        {
            return false;
        }
        std::string error;
        if (input)
        {
            return (added->OutputPin && added->SplitPins.empty() && graph.Connect(added->OutputPin, pin, error)) ||
                   (!added->SplitPins.empty() && graph.Connect(added->SplitPins[0], pin, error));
        }
        const auto pins = added->InputPins;
        return std::any_of(pins.begin(), pins.end(), [&](uint64_t target) { return graph.Connect(pin, target, error); });
    }

    // このピンへつなげられるノードか（追加メニューの絞り込み）
    inline bool CanAttach(const MaterialGraph& graph, MaterialNodeKind kind, uint64_t pin)
    {
        MaterialGraph candidate = graph;
        const auto id = candidate.AddNode(kind, 0, 0);
        return id && Attach(candidate, id, pin);
    }

    struct Rect
    {
        uint64_t Node = 0;
        float X = 0, Y = 0, Width = 0, Height = 0;
    };

    enum class Arrange
    {
        Left,
        Right,
        Top,
        Bottom,
        CenterX,
        CenterY,
        SpreadX,
        SpreadY
    };

    // 動かした後の位置を返す。Spread は両端を固定して、すき間を等しくする
    inline std::vector<Rect> Align(std::vector<Rect> nodes, Arrange mode)
    {
        if (nodes.size() < 2)
        {
            return nodes;
        }
        float left = nodes[0].X, top = nodes[0].Y, right = left + nodes[0].Width, bottom = top + nodes[0].Height;
        float widths = 0, heights = 0;
        for (const auto& node : nodes)
        {
            left = (std::min)(left, node.X);
            top = (std::min)(top, node.Y);
            right = (std::max)(right, node.X + node.Width);
            bottom = (std::max)(bottom, node.Y + node.Height);
            widths += node.Width;
            heights += node.Height;
        }
        const bool horizontal = mode == Arrange::SpreadX;
        if (horizontal || mode == Arrange::SpreadY)
        {
            std::stable_sort(nodes.begin(), nodes.end(), [&](const Rect& a, const Rect& b) {
                return horizontal ? a.X < b.X : a.Y < b.Y;
            });
            const float gap = ((horizontal ? right - left - widths : bottom - top - heights)) /
                              static_cast<float>(nodes.size() - 1);
            float next = horizontal ? left : top;
            for (auto& node : nodes)
            {
                (horizontal ? node.X : node.Y) = next;
                next += (horizontal ? node.Width : node.Height) + gap;
            }
            return nodes;
        }
        for (auto& node : nodes)
        {
            switch (mode)
            {
                case Arrange::Left:
                    node.X = left;
                    break;
                case Arrange::Right:
                    node.X = right - node.Width;
                    break;
                case Arrange::Top:
                    node.Y = top;
                    break;
                case Arrange::Bottom:
                    node.Y = bottom - node.Height;
                    break;
                case Arrange::CenterX:
                    node.X = (left + right - node.Width) * 0.5f;
                    break;
                default:
                    node.Y = (top + bottom - node.Height) * 0.5f;
                    break;
            }
        }
        return nodes;
    }

    // 選択を囲むコメントを作る
    inline uint64_t AddComment(MaterialGraph& graph, const std::vector<Rect>& nodes, float x, float y)
    {
        constexpr float kMargin = 24.0f, kTitle = 40.0f;
        const auto id = graph.AddNode(MaterialNodeKind::Group, x, y);
        auto* comment = graph.FindNode(id);
        if (!comment || nodes.empty())
        {
            return id;
        }
        const auto box = Align(nodes, Arrange::Left);
        float left = box[0].X, top = nodes[0].Y, right = left, bottom = top;
        for (const auto& node : nodes)
        {
            top = (std::min)(top, node.Y);
            right = (std::max)(right, node.X + node.Width);
            bottom = (std::max)(bottom, node.Y + node.Height);
        }
        comment->Position = {left - kMargin, top - kMargin - kTitle};
        comment->GroupSize = {right - left + kMargin * 2, bottom - top + kMargin * 2};
        return id;
    }
}
