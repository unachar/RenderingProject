#include "pch.h"
#include "niagaragraph.h"
#include "graphvisuals.h"
#include "graphui.h"
#include "editormenus.h"
#include <unordered_map>
#include <unordered_set>
#include "../../External/imgui-node-editor/imgui_node_editor.h"
#include <imgui.h>
#include <cmath>

namespace NiagaraGraph
{
    namespace Nodes = ax::NodeEditor;

    const ImVec4 kOutputColor{0.95f, 0.72f, 0.32f, 1.0f}; // シミュレーション出力の色

    bool Draw(Niagara::Module& module, Nodes::EditorContext* context, std::string& diagnostic, ViewState& view)
    {
        bool changed = false;
        Nodes::SetCurrentEditor(context);
        static char paletteSearch[64]{};
        static ImVec2 addPosition{};
        bool openPalette = false;
        bool paletteAtCenter = false; // ツールバーから開いたときは画面の中央に置く
        {
            GraphUI::ToolbarScope toolbar;
            if (ImGui::Button("+ ノード"))
            {
                openPalette = true;
                paletteAtCenter = true;
            }
            ImGui::SetItemTooltip("ノードを追加（キャンバスの右クリック / Tab でも開きます）");
            GraphUI::ContinueToolbar();
            if (ImGui::Button("選択ノードを出力に"))
            {
                Nodes::NodeId selected;
                if (Nodes::GetSelectedNodes(&selected, 1) == 1)
                {
                    if (const auto* node = module.Graph.FindNode(selected.Get()); node && node->OutputPin != 0)
                    {
                        module.OutputPin = node->OutputPin;
                        changed = true;
                    }
                }
            }
            ImGui::SetItemTooltip("選んだノードの出力を、このモジュールのシミュレーション出力にします");
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            GraphUI::HelpMarker("使える入力:\n"
                                "World Position: 粒子位置\n"
                                "Time: システム時刻\n"
                                "Particles.NormalizedAge: 寿命比率\n"
                                "パラメーター: 名前で参照");
        }
        // 毎フレームのハッシュテーブル確保と線形リンク走査を避けるため、作業用マップを再利用する
        static std::unordered_set<uint64_t> connected;
        static std::unordered_map<uint64_t, const MaterialGraphLink*> inputLinkMap;
        connected.clear();
        inputLinkMap.clear();
        for (const auto& link : module.Graph.Links)
        {
            connected.insert(link.SourcePin);
            connected.insert(link.TargetPin);
            inputLinkMap[link.TargetPin] = &link;
        }
        GraphVisuals::PushCanvasStyle();
        const ImVec2 canvasScreenMin = ImGui::GetCursorScreenPos();
        const ImVec2 canvasAvail = ImGui::GetContentRegionAvail();
        const float canvasHeight = (std::max)(120.0f, canvasAvail.y);
        const ImVec2 canvasScreenMax(canvasScreenMin.x + (std::max)(canvasAvail.x, 1.0f),
                                     canvasScreenMin.y + canvasHeight);
        Nodes::Begin("NiagaraModuleCanvas", {0, canvasHeight});
        const float canvasFontDensity = GraphUI::CanvasFontDensity();
        GraphUI::SetCanvasFontDensity(canvasFontDensity); // 拡大しても文字をくっきり
        const bool canvasHovered = ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows);
        const ImVec2 canvasVisibleMin = Nodes::ScreenToCanvas(canvasScreenMin);
        const ImVec2 canvasVisibleMax = Nodes::ScreenToCanvas(canvasScreenMax);
        for (auto& node : module.Graph.Nodes)
        {
            if (node.Kind == MaterialNodeKind::Output)
            {
                continue;
            }
            const auto& definition = MaterialGraph::Definition(node.Kind);
            const bool simulationOutput =
                module.OutputPin == node.OutputPin ||
                std::find(node.SplitPins.begin(), node.SplitPins.end(), module.OutputPin) != node.SplitPins.end();
            if (simulationOutput)
            {
                Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, kOutputColor);
                Nodes::PushStyleVar(Nodes::StyleVar_NodeBorderWidth, 2.0f);
            }
            ImGui::PushID(static_cast<int>(node.Id));
            Nodes::BeginNode(Nodes::NodeId(node.Id));
            const ImVec2 start = ImGui::GetCursorScreenPos();
            const float width = (std::max)(220.0f, ImGui::CalcTextSize(definition.Name).x + 90.0f);
            ImGui::TextUnformatted(definition.Name);
            const float headerBottom = ImGui::GetItemRectMax().y;
            if (node.OutputPin && node.SplitPins.empty())
            {
                ImGui::SameLine();
                ImGui::SetCursorScreenPos({start.x + width - GraphVisuals::PinIconWidth(), start.y});
                Nodes::BeginPin(Nodes::PinId(node.OutputPin), Nodes::PinKind::Output);
                Nodes::PinPivotAlignment({1, 0.5f});
                Nodes::PinPivotSize({0, 0});
                GraphVisuals::PinIcon(GraphVisuals::TypeColor(module.Graph.ResolveOutputType(node.Id)),
                                      connected.contains(node.OutputPin));
                Nodes::EndPin();
            }
            ImGui::Dummy({width, 4});
            if (simulationOutput)
            {
                // バッジ：出力の色の角丸の帯に文字
                const ImVec2 badgeMin = ImGui::GetCursorScreenPos();
                const char* badge = "● シミュレーション出力";
                const ImVec2 textSize = ImGui::CalcTextSize(badge);
                ImGui::GetWindowDrawList()->AddRectFilled(
                    badgeMin, {badgeMin.x + textSize.x + 10, badgeMin.y + textSize.y + 2},
                    ImGui::ColorConvertFloat4ToU32({kOutputColor.x, kOutputColor.y, kOutputColor.z, 0.22f}), 3.0f);
                ImGui::SetCursorScreenPos({badgeMin.x + 5, badgeMin.y + 1});
                ImGui::TextColored(kOutputColor, "%s", badge);
                ImGui::Dummy({0, 2});
            }
            const bool parameter =
                node.Kind == MaterialNodeKind::ScalarParameter || node.Kind == MaterialNodeKind::VectorParameter ||
                node.Kind == MaterialNodeKind::Vector2Parameter || node.Kind == MaterialNodeKind::ColorParameter;
            if (parameter)
            {
                char name[256]{};
                snprintf(name, sizeof(name), "%s", node.Name.c_str());
                ImGui::SetNextItemWidth(160.0f);
                if (ImGui::InputText("名前", name, sizeof(name)))
                {
                    node.Name = name;
                    changed = true;
                }
            }
            if (MaterialGraph::IsComponentConstant(node.Kind) || parameter || node.Kind == MaterialNodeKind::Constant)
            {
                const int components = (std::clamp)(static_cast<int>(definition.OutputType), 1, 4);
                ImGui::SetNextItemWidth(180.0f);
                changed |= ImGui::DragScalarN("値", ImGuiDataType_Float, node.Value.data(), components, 0.01f);
            }
            const size_t rows = (std::max)(node.InputPins.size(), node.SplitPins.size());
            for (size_t index = 0; index < rows; ++index)
            {
                const float rowY = ImGui::GetCursorScreenPos().y;
                if (index < node.InputPins.size())
                {
                    const auto pin = node.InputPins[index];
                    const MaterialGraphLink* link = nullptr;
                    const auto linkIter = inputLinkMap.find(pin);
                    if (linkIter != inputLinkMap.end())
                    {
                        link = linkIter->second;
                    }
                    const bool component =
                        MaterialGraph::IsComponentConstant(node.Kind) && node.Kind != MaterialNodeKind::Constant;
                    const auto type =
                        link ? module.Graph.PinOutputType(link->SourcePin) : definition.Inputs[index].Type;
                    Nodes::BeginPin(Nodes::PinId(pin), Nodes::PinKind::Input);
                    Nodes::PinPivotAlignment({0, 0.5f});
                    Nodes::PinPivotSize({0, 0});
                    const auto color = component ? ImGui::ColorConvertFloat4ToU32(GraphVisuals::ComponentColor(index))
                                                 : GraphVisuals::TypeColor(type);
                    GraphVisuals::PinIcon(color, link != nullptr);
                    ImGui::SameLine(0, 4);
                    ImGui::TextUnformatted(component ? GraphVisuals::ComponentName(index)
                                                     : definition.Inputs[index].Name);
                    Nodes::EndPin();
                    if (!link && (component || MaterialGraph::IsPinValueEditable(node.Kind, index)))
                    {
                        float value =
                            component ? node.Value[index] : MaterialGraph::UnconnectedInputValue(node, index)[0];
                        ImGui::PushID(static_cast<int>(index));
                        ImGui::SameLine();
                        ImGui::SetNextItemWidth(64);
                        if (ImGui::DragFloat("##InputValue", &value, 0.01f))
                        {
                            if (component)
                            {
                                node.Value[index] = value;
                            }
                            else
                            {
                                node.PinValues.resize(node.InputPins.size(), std::nanf(""));
                                node.PinValues[index] = value;
                            }
                            changed = true;
                        }
                        ImGui::PopID();
                    }
                }
                if (index < node.SplitPins.size())
                {
                    if (index < node.InputPins.size())
                    {
                        ImGui::SameLine();
                    }
                    ImGui::SetCursorScreenPos({(std::max)(start.x + width - 76, ImGui::GetCursorScreenPos().x), rowY});
                    Nodes::BeginPin(Nodes::PinId(node.SplitPins[index]), Nodes::PinKind::Output);
                    Nodes::PinPivotAlignment({1, 0.5f});
                    Nodes::PinPivotSize({0, 0});
                    ImGui::TextColored(GraphVisuals::ComponentColor(index), "%s", GraphVisuals::ComponentName(index));
                    ImGui::SameLine(0, 4);
                    GraphVisuals::PinIcon(ImGui::ColorConvertFloat4ToU32(GraphVisuals::ComponentColor(index)),
                                          connected.contains(node.SplitPins[index]));
                    Nodes::EndPin();
                }
            }
            ImGui::Dummy({width, 6});
            Nodes::EndNode();
            if (simulationOutput)
            {
                Nodes::PopStyleVar();
                Nodes::PopStyleColor();
            }
            const Nodes::NodeId nodeId(node.Id);
            const auto position = Nodes::GetNodePosition(nodeId);
            const auto nodeSize = Nodes::GetNodeSize(nodeId);
            const float cullMargin = 24.0f;
            const bool nodeVisible = position.x + nodeSize.x + cullMargin >= canvasVisibleMin.x &&
                                     position.x - cullMargin <= canvasVisibleMax.x &&
                                     position.y + nodeSize.y + cullMargin >= canvasVisibleMin.y &&
                                     position.y - cullMargin <= canvasVisibleMax.y;
            if (nodeVisible)
            {
                GraphVisuals::DrawHeader(nodeId, headerBottom, GraphVisuals::Category(node.Kind).Color);
            }
            if (position.x != node.Position[0] || position.y != node.Position[1])
            {
                node.Position = {position.x, position.y};
                changed = true;
            }
            ImGui::PopID();
        }
        static std::unordered_set<uint64_t> selectedNodes;
        selectedNodes.clear();
        if (const int selectedCount = Nodes::GetSelectedObjectCount(); selectedCount > 0)
        {
            std::vector<Nodes::NodeId> selection(static_cast<size_t>(selectedCount));
            const int nodes = Nodes::GetSelectedNodes(selection.data(), selectedCount);
            for (int i = 0; i < nodes; ++i)
            {
                selectedNodes.insert(static_cast<uint64_t>(selection[i].Get()));
            }
        }
        for (const auto& link : module.Graph.Links)
        {
            auto color =
                ImGui::ColorConvertU32ToFloat4(GraphVisuals::TypeColor(module.Graph.PinOutputType(link.SourcePin)));
            float thickness = 2.0f;
            if (!selectedNodes.empty())
            {
                const auto* source = module.Graph.FindPinNode(link.SourcePin);
                const auto* target = module.Graph.FindPinNode(link.TargetPin);
                const bool adjacent = (source && selectedNodes.contains(source->Id)) ||
                                      (target && selectedNodes.contains(target->Id));
                color.w = adjacent ? 1.0f : 0.18f;
                thickness = adjacent ? 3.0f : 1.75f;
            }
            Nodes::Link(Nodes::LinkId(link.Id), Nodes::PinId(link.SourcePin), Nodes::PinId(link.TargetPin), color,
                        thickness);
        }
        if (Nodes::BeginCreate())
        {
            Nodes::PinId first, second;
            if (Nodes::QueryNewLink(&first, &second) && first && second)
            {
                uint64_t source = first.Get();
                uint64_t target = second.Get();
                bool input = false;
                module.Graph.FindPinNode(source, &input);
                if (input)
                {
                    std::swap(source, target);
                }
                std::string error;
                if (module.Graph.CanConnect(source, target, error))
                {
                    if (Nodes::AcceptNewItem())
                    {
                        changed |= module.Graph.Connect(source, target, diagnostic);
                    }
                }
                else
                {
                    Nodes::RejectNewItem();
                    diagnostic = error;
                }
            }
        }
        Nodes::EndCreate();
        if (Nodes::BeginDelete())
        {
            Nodes::LinkId link;
            while (Nodes::QueryDeletedLink(&link))
            {
                if (Nodes::AcceptDeletedItem())
                {
                    changed |= module.Graph.RemoveLink(link.Get());
                }
            }
            Nodes::NodeId node;
            while (Nodes::QueryDeletedNode(&node))
            {
                const auto* model = module.Graph.FindNode(node.Get());
                if (model && Nodes::AcceptDeletedItem())
                {
                    if (module.OutputPin == model->OutputPin ||
                        std::find(model->SplitPins.begin(), model->SplitPins.end(), module.OutputPin) !=
                            model->SplitPins.end())
                    {
                        module.OutputPin = 0;
                    }
                    changed |= module.Graph.RemoveNode(node.Get());
                }
            }
        }
        Nodes::EndDelete();
        static Nodes::PinId contextPin;
        static Nodes::NodeId contextNode;
        if (Nodes::ShowBackgroundContextMenu())
        {
            openPalette = true;
        }
        const bool nodeMenu = Nodes::ShowNodeContextMenu(&contextNode);
        const auto& io = ImGui::GetIO();
        if (canvasHovered && !io.WantTextInput && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt &&
            ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            openPalette = true;
        }
        Nodes::Suspend();
        GraphUI::SetCanvasFontDensity(1.0f); // ポップアップは画面座標（等倍）
        if (nodeMenu)
        {
            if (!Nodes::IsNodeSelected(contextNode))
            {
                Nodes::SelectNode(contextNode);
            }
            ImGui::OpenPopup("NiagaraNodeMenu");
        }
        if (ImGui::BeginPopup("NiagaraNodeMenu"))
        {
            // UE と同じく、ノードの右クリックは「ノードの操作」
            if (const auto* node = module.Graph.FindNode(contextNode.Get()))
            {
                ImGui::TextDisabled("%s", MaterialGraph::Definition(node->Kind).Name);
                EditorMenus::Section("ノードの操作");
                if (EditorMenus::Item(VectorIcons::Icon::Check, "このノードを出力に", nullptr, node->OutputPin != 0,
                                      0, module.OutputPin == node->OutputPin))
                {
                    module.OutputPin = node->OutputPin;
                    changed = true;
                }
                if (EditorMenus::Item(VectorIcons::Icon::Delete, "削除", "Delete"))
                {
                    Nodes::DeleteNode(contextNode); // 次のフレームの BeginDelete で消す（Delete キーと同じ経路）
                }
            }
            ImGui::EndPopup();
        }
        if (openPalette)
        {
            const ImVec2 center((canvasScreenMin.x + canvasScreenMax.x) * 0.5f, (canvasScreenMin.y + canvasScreenMax.y) * 0.5f);
            addPosition = Nodes::ScreenToCanvas(paletteAtCenter ? center : ImGui::GetMousePos());
            paletteSearch[0] = '\0';
            ImGui::OpenPopup("NiagaraNodePalette");
        }
        if (ImGui::BeginPopup("NiagaraNodePalette"))
        {
            MaterialNodeKind kind{};
            if (GraphUI::NodePalette(paletteSearch, sizeof(paletteSearch),
                                     [](MaterialNodeKind candidate) { return Niagara::SupportsGraphNode(candidate); }, kind))
            {
                const auto id = module.Graph.AddNode(kind, addPosition.x, addPosition.y);
                Nodes::SetNodePosition(Nodes::NodeId(id), addPosition);
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (Nodes::ShowPinContextMenu(&contextPin))
        {
            ImGui::OpenPopup("NiagaraPinMenu");
        }
        if (ImGui::BeginPopup("NiagaraPinMenu"))
        {
            bool input = false;
            size_t inputIndex = 0;
            const auto* node = module.Graph.FindPinNode(contextPin.Get(), &input, &inputIndex);
            if (node)
            {
                EditorMenus::Section("ピンの操作");
                if (input && inputIndex < node->PinValues.size() &&
                    EditorMenus::MenuItem(VectorIcons::Icon::Undo, "既定値に戻す"))
                {
                    module.Graph.FindNode(node->Id)->PinValues[inputIndex] = std::nanf("");
                    changed = true;
                }
                if (!input)
                {
                    if (EditorMenus::MenuItem(VectorIcons::Icon::Check, "このピンを出力に"))
                    {
                        module.OutputPin = contextPin.Get();
                        changed = true;
                    }
                    if (node->SplitPins.empty() && module.Graph.CanSplitOutput(node->Id) &&
                        EditorMenus::MenuItem(VectorIcons::Icon::Unlink, "ピンを分割"))
                    {
                        changed |= module.Graph.SplitOutput(node->Id, diagnostic);
                    }
                    if (!node->SplitPins.empty() && EditorMenus::MenuItem(VectorIcons::Icon::Link, "ピンを統合"))
                    {
                        if (std::find(node->SplitPins.begin(), node->SplitPins.end(), module.OutputPin) !=
                            node->SplitPins.end())
                        {
                            module.OutputPin = node->OutputPin;
                        }
                        changed |= module.Graph.RecombineOutput(node->Id);
                    }
                }
                if (connected.contains(contextPin.Get()) && EditorMenus::MenuItem(VectorIcons::Icon::Unlink, "接続を解除"))
                {
                    std::vector<uint64_t> links;
                    for (const auto& link : module.Graph.Links)
                    {
                        if (link.SourcePin == contextPin.Get() || link.TargetPin == contextPin.Get())
                        {
                            links.push_back(link.Id);
                        }
                    }
                    for (const auto id : links)
                    {
                        changed |= module.Graph.RemoveLink(id);
                    }
                }
            }
            ImGui::EndPopup();
        }
        Nodes::Resume();
        GraphUI::SetCanvasFontDensity(canvasFontDensity);
        Nodes::End();
        GraphUI::SetCanvasFontDensity(1.0f);
        // キャンバスの上に重ねる操作ボタンとミニマップ（ノードより前に出すため End の後に描く）
        switch (GraphUI::CanvasOverlay(canvasScreenMin, canvasScreenMax, view.ShowMinimap, view.Maximized))
        {
            case GraphUI::OverlayAction::Frame:
                Nodes::NavigateToContent();
                break;
            case GraphUI::OverlayAction::ToggleMinimap:
                view.ShowMinimap = !view.ShowMinimap;
                break;
            case GraphUI::OverlayAction::ToggleMaximize:
                view.Maximized = !view.Maximized;
                break;
            case GraphUI::OverlayAction::None:
                break;
        }
        if (view.ShowMinimap)
        {
            GraphUI::Minimap(canvasScreenMin, canvasScreenMax, [&module](uint64_t id) {
                const auto* node = module.Graph.FindNode(id);
                return node ? GraphVisuals::Category(node->Kind).Color : 0u;
            });
        }
        Nodes::PopStyleColor(6);
        Nodes::SetCurrentEditor(nullptr);
        return changed;
    }
}
