#include "pch.h"
#include "niagaragraph.h"
#include "niagaragraphediting.h"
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

    namespace
    {
        namespace Editing = NiagaraGraphEditing;

        // コピーした内容はモジュールやエミッターをまたいで貼り付けられる
        Editing::Clip clipboard;

        std::vector<uint64_t> SelectedNodeIds()
        {
            std::vector<Nodes::NodeId> selection(static_cast<size_t>((std::max)(Nodes::GetSelectedObjectCount(), 0)));
            const int count = selection.empty() ? 0 : Nodes::GetSelectedNodes(selection.data(), static_cast<int>(selection.size()));
            std::vector<uint64_t> ids;
            for (int i = 0; i < count; ++i)
            {
                ids.push_back(static_cast<uint64_t>(selection[i].Get()));
            }
            return ids;
        }

        std::vector<Editing::Rect> NodeRects(const std::vector<uint64_t>& ids)
        {
            std::vector<Editing::Rect> rects;
            for (const auto id : ids)
            {
                const auto position = Nodes::GetNodePosition(Nodes::NodeId(id));
                const auto size = Nodes::GetNodeSize(Nodes::NodeId(id));
                rects.push_back({id, position.x, position.y, size.x, size.y});
            }
            return rects;
        }

        // モデルに追加したノードをキャンバスに置いて選択する
        void PlaceAndSelect(const MaterialGraph& graph, const std::vector<uint64_t>& ids)
        {
            Nodes::ClearSelection();
            for (const auto id : ids)
            {
                const auto* node = graph.FindNode(id);
                if (!node)
                {
                    continue;
                }
                Nodes::SetNodePosition(Nodes::NodeId(id), {node->Position[0], node->Position[1]});
                if (node->Kind == MaterialNodeKind::Group)
                {
                    Nodes::SetGroupSize(Nodes::NodeId(id), {node->GroupSize[0], node->GroupSize[1]});
                }
                Nodes::SelectNode(Nodes::NodeId(id), true);
            }
        }

        std::string FormatValue(const Niagara::GraphNodeValue& value)
        {
            std::string text = value.Components > 1 ? "(" : "";
            for (int i = 0; i < value.Components; ++i)
            {
                char number[32];
                snprintf(number, sizeof(number), "%s%.3g", i ? ", " : "", value.Value[i]);
                text += number;
            }
            return value.Components > 1 ? text + ")" : text;
        }

        bool DrawComment(MaterialGraphNode& node)
        {
            bool changed = false;
            const ImVec4 color{node.Value[0], node.Value[1], node.Value[2], 1.0f};
            const auto tint = [&](float alpha) { return ImVec4(color.x, color.y, color.z, alpha); };
            Nodes::PushStyleColor(Nodes::StyleColor_NodeBg, tint(0.2f));
            Nodes::PushStyleColor(Nodes::StyleColor_NodeBorder, tint(0.8f));
            Nodes::PushStyleColor(Nodes::StyleColor_GroupBg, tint(0.2f));
            Nodes::PushStyleColor(Nodes::StyleColor_GroupBorder, tint(0.8f));
            Nodes::BeginNode(Nodes::NodeId(node.Id));
            ImGui::PushID(static_cast<int>(node.Id));
            char title[256]{};
            snprintf(title, sizeof(title), "%s", node.Name.c_str());
            ImGui::SetNextItemWidth((std::max)(node.GroupSize[0] - 16.0f, 120.0f));
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0.18f));
            if (ImGui::InputText("##CommentTitle", title, sizeof(title)))
            {
                node.Name = title;
                changed = true;
            }
            ImGui::PopStyleColor();
            Nodes::Group({node.GroupSize[0], node.GroupSize[1]});
            const ImVec2 size = ImGui::GetItemRectSize();
            if (std::abs(size.x - node.GroupSize[0]) > 1.0f || std::abs(size.y - node.GroupSize[1]) > 1.0f)
            {
                node.GroupSize = {size.x, size.y};
                changed = true;
            }
            ImGui::PopID();
            Nodes::EndNode();
            Nodes::PopStyleColor(4);
            return changed;
        }

        // ノードの種類ごとの設定（ピンでは表せないもの）
        bool DrawSettings(MaterialGraphNode& node)
        {
            bool changed = false;
            switch (node.Kind)
            {
                case MaterialNodeKind::StaticSwitch: {
                    bool value = node.Value[0] > 0.5f;
                    if (ImGui::Checkbox("True を使う", &value))
                    {
                        node.Value[0] = value ? 1.0f : 0.0f;
                        changed = true;
                    }
                    break;
                }
                case MaterialNodeKind::ComponentMask:
                    for (int i = 0; i < 4; ++i)
                    {
                        bool value = node.Value[i] > 0.5f;
                        if (i)
                        {
                            ImGui::SameLine();
                        }
                        if (ImGui::Checkbox(GraphVisuals::ComponentName(i), &value))
                        {
                            node.Value[i] = value ? 1.0f : 0.0f;
                            changed = true;
                        }
                    }
                    break;
                case MaterialNodeKind::Swizzle: {
                    char text[5]{};
                    for (int i = 0; i < 4 && node.Value[i] >= 0.0f; ++i)
                    {
                        text[i] = "xyzw"[std::clamp(static_cast<int>(node.Value[i]), 0, 3)];
                    }
                    ImGui::SetNextItemWidth(80.0f);
                    if (ImGui::InputText("成分の並び", text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue))
                    {
                        std::array<float, 4> value{-1, -1, -1, -1};
                        int count = 0;
                        for (const char* c = text; *c; ++c)
                        {
                            const std::string_view names = "xyzwrgba";
                            const auto index = names.find(*c);
                            if (index != std::string_view::npos)
                            {
                                value[count++] = static_cast<float>(index % 4);
                            }
                        }
                        if (count)
                        {
                            node.Value = value;
                            changed = true;
                        }
                    }
                    break;
                }
                default:
                    break;
            }
            return changed;
        }

        // パラメーターノードが読む値の一覧（成分数が合うものだけ）
        bool ParameterMenu(MaterialGraphNode& node, const Source& source)
        {
            const int components = static_cast<int>(MaterialGraph::Definition(node.Kind).OutputType);
            bool changed = false;
            const auto choice = [&](const char* name, const char* detail) {
                if (EditorMenus::MenuItem(VectorIcons::Icon::Variable, name, detail, node.Name == name))
                {
                    node.Name = name;
                    changed = true;
                }
            };
            EditorMenus::Section("粒子の値");
            for (const auto& input : Niagara::BuiltinInputs())
            {
                if (input.Components == components)
                {
                    choice(input.Name, input.Description);
                }
            }
            bool first = true;
            for (const auto& parameter : source.System.Parameters)
            {
                const auto type = parameter.Type;
                const int count = type == Niagara::ParameterType::Vector2   ? 2
                                  : type == Niagara::ParameterType::Vector3 ? 3
                                  : type == Niagara::ParameterType::Vector4 || type == Niagara::ParameterType::Color ? 4
                                                                                                                   : 1;
                if (count != components)
                {
                    continue;
                }
                if (first)
                {
                    EditorMenus::Section("パラメーター");
                    first = false;
                }
                choice(parameter.Name.c_str(), nullptr);
            }
            return changed;
        }
    }

    bool Draw(Niagara::Module& module, Nodes::EditorContext* context, std::string& diagnostic, ViewState& view,
              const Source& source)
    {
        bool changed = false;
        static uint64_t parameterNode = 0; // パラメーターの一覧を開いているノード
        bool openParameterMenu = false;
        static uint64_t palettePin = 0; // 線を引いて開いたときの、つなぐ元のピン
        static std::unordered_set<int> paletteKinds;
        // 値と診断はノードの見た目だけに使うので、毎フレームではなく間隔をあけて計算する
        static std::unordered_map<uint64_t, Niagara::GraphNodeValue> values;
        static std::unordered_map<uint64_t, MaterialGraphDiagnostic> problems;
        static double nextInspection = 0.0;
        static uint64_t inspectedModule = 0;
        if (ImGui::GetTime() >= nextInspection || inspectedModule != module.Id)
        {
            nextInspection = ImGui::GetTime() + 0.1;
            inspectedModule = module.Id;
            values.clear();
            if (view.ShowValues && source.Particle)
            {
                values = Niagara::InspectGraph(module, source.System, *source.Particle, source.Time);
            }
            problems.clear();
            for (auto& problem : Niagara::DiagnoseGraph(module, source.System))
            {
                auto& entry = problems[problem.Node];
                if (entry.Message.empty() || (problem.Error && !entry.Error))
                {
                    entry = std::move(problem);
                }
            }
        }
        Nodes::SetCurrentEditor(context);
        static char paletteSearch[64]{};
        static ImVec2 addPosition{};
        bool openPalette = false;
        bool paletteAtCenter = false; // ツールバーから開いたときは画面の中央に置く
        {
            GraphUI::ToolbarScope toolbar;
            if (ImGui::Button("+ ノード"))
            {
                palettePin = 0;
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
            GraphUI::ContinueToolbar();
            GraphUI::ToolbarToggle("値を表示", view.ShowValues);
            ImGui::SetItemTooltip("プレビュー中の粒子 1 つについて、各ノードの計算結果を表示します");
            ImGui::SameLine();
            ImGui::AlignTextToFramePadding();
            GraphUI::HelpMarker("使える入力:\n"
                                "World Position: 粒子位置\n"
                                "Time: システム時刻\n"
                                "パラメーターノードの ▼: 粒子の値とパラメーターの一覧\n\n"
                                "操作:\n"
                                "ピンから何もない所へドラッグ: つながるノードを追加\n"
                                "Ctrl+C / X / V: コピー / 切り取り / 貼り付け\n"
                                "Ctrl+D: 複製　C: コメントで囲む　Delete: 削除");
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
        const auto syncPosition = [&](MaterialGraphNode& node) {
            const auto position = Nodes::GetNodePosition(Nodes::NodeId(node.Id));
            if (position.x == FLT_MAX)
            {
                return;
            }
            // キャンバスは位置を整数に丸める。丸めだけの差は編集として扱わない
            const bool moved = std::abs(position.x - node.Position[0]) > 1.0f || std::abs(position.y - node.Position[1]) > 1.0f;
            node.Position = {position.x, position.y};
            changed |= moved;
        };
        // コメントを先に描いて、ノードの後ろに置く
        for (auto& node : module.Graph.Nodes)
        {
            if (node.Kind == MaterialNodeKind::Group)
            {
                changed |= DrawComment(node);
                syncPosition(node);
            }
        }
        for (auto& node : module.Graph.Nodes)
        {
            if (node.Kind == MaterialNodeKind::Output || node.Kind == MaterialNodeKind::Group)
            {
                continue;
            }
            const auto problem = problems.find(node.Id);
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
                ImGui::SameLine();
                if (ImGui::ArrowButton("##ChooseParameter", ImGuiDir_Down))
                {
                    parameterNode = node.Id;
                    openParameterMenu = true;
                }
            }
            changed |= DrawSettings(node);
            // パラメーターの値は一覧の側にある。ここで編集できるように見せない
            if (!parameter && (MaterialGraph::IsComponentConstant(node.Kind) || node.Kind == MaterialNodeKind::Constant))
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
            if (const auto value = values.find(node.Id); value != values.end() && view.ShowValues)
            {
                ImGui::TextDisabled("= %s", FormatValue(value->second).c_str());
            }
            if (problem != problems.end())
            {
                ImGui::PushStyleColor(ImGuiCol_Text, problem->second.Error ? GraphUI::kErrorColor : GraphUI::kWarningColor);
                ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
                ImGui::TextWrapped("%s", problem->second.Message.c_str());
                ImGui::PopTextWrapPos();
                ImGui::PopStyleColor();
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
            syncPosition(node);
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
            Nodes::PinId dragged;
            if (Nodes::QueryNewNode(&dragged) && Nodes::AcceptNewItem())
            {
                palettePin = dragged.Get();
                paletteKinds.clear();
                for (const auto& definition : MaterialGraph::Definitions())
                {
                    if (Niagara::SupportsGraphNode(definition.Kind) && definition.Kind != MaterialNodeKind::Output &&
                        definition.Kind != MaterialNodeKind::Group &&
                        Editing::CanAttach(module.Graph, definition.Kind, palettePin))
                    {
                        paletteKinds.insert(static_cast<int>(definition.Kind));
                    }
                }
                openPalette = true;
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
            palettePin = 0;
        }
        const bool nodeMenu = Nodes::ShowNodeContextMenu(&contextNode);
        const auto& io = ImGui::GetIO();
        if (canvasHovered && !io.WantTextInput && !io.KeyCtrl && !io.KeyShift && !io.KeyAlt &&
            ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            openPalette = true;
            palettePin = 0;
        }
        const auto selection = SelectedNodeIds();
        const auto paste = [&](const Editing::Clip& clip, ImVec2 at) {
            const auto added = Editing::Paste(module.Graph, clip, at.x, at.y, diagnostic);
            if (!added.empty())
            {
                PlaceAndSelect(module.Graph, added);
                changed = true;
            }
        };
        const auto duplicate = [&] {
            const auto clip = Editing::Copy(module.Graph, selection);
            if (!clip.Nodes.empty())
            {
                float x = clip.Nodes[0].Position[0], y = clip.Nodes[0].Position[1];
                for (const auto& node : clip.Nodes)
                {
                    x = (std::min)(x, node.Position[0]);
                    y = (std::min)(y, node.Position[1]);
                }
                paste(clip, {x + 32, y + 32});
            }
        };
        const auto erase = [&] {
            for (const auto id : selection)
            {
                Nodes::DeleteNode(Nodes::NodeId(id));
            }
        };
        const auto comment = [&] {
            const auto at = Nodes::ScreenToCanvas(ImGui::GetMousePos());
            if (const auto id = Editing::AddComment(module.Graph, NodeRects(selection), at.x, at.y))
            {
                PlaceAndSelect(module.Graph, {id});
                changed = true;
            }
        };
        if (canvasHovered && !io.WantTextInput && !ImGui::IsAnyItemActive())
        {
            if (io.KeyCtrl && !io.KeyShift && !io.KeyAlt)
            {
                const bool cut = ImGui::IsKeyPressed(ImGuiKey_X, false);
                if ((cut || ImGui::IsKeyPressed(ImGuiKey_C, false)) && !selection.empty())
                {
                    clipboard = Editing::Copy(module.Graph, selection);
                    if (cut)
                    {
                        erase();
                    }
                }
                if (ImGui::IsKeyPressed(ImGuiKey_V, false))
                {
                    paste(clipboard, Nodes::ScreenToCanvas(ImGui::GetMousePos()));
                }
                if (ImGui::IsKeyPressed(ImGuiKey_D, false))
                {
                    duplicate();
                }
            }
            else if (!io.KeyCtrl && !io.KeyShift && !io.KeyAlt && ImGui::IsKeyPressed(ImGuiKey_C, false))
            {
                comment();
            }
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
        if (openParameterMenu)
        {
            ImGui::OpenPopup("NiagaraParameterMenu");
        }
        if (ImGui::BeginPopup("NiagaraParameterMenu"))
        {
            if (auto* node = module.Graph.FindNode(parameterNode))
            {
                changed |= ParameterMenu(*node, source);
            }
            ImGui::EndPopup();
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
                if (EditorMenus::MenuItem(VectorIcons::Icon::Copy, "コピー", "Ctrl+C"))
                {
                    clipboard = Editing::Copy(module.Graph, selection);
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Duplicate, "複製", "Ctrl+D"))
                {
                    duplicate();
                }
                if (EditorMenus::MenuItem(VectorIcons::Icon::Delete, "削除", "Delete"))
                {
                    erase(); // 次のフレームの BeginDelete で消す（Delete キーと同じ経路）
                }
                EditorMenus::Section("整理");
                if (EditorMenus::MenuItem(VectorIcons::Icon::Add, "コメントで囲む", "C"))
                {
                    comment();
                }
                if (EditorMenus::Menu(VectorIcons::Icon::SelectAll, "整列", selection.size() > 1))
                {
                    const std::pair<const char*, Editing::Arrange> modes[] = {
                        {"左揃え", Editing::Arrange::Left},          {"右揃え", Editing::Arrange::Right},
                        {"上揃え", Editing::Arrange::Top},           {"下揃え", Editing::Arrange::Bottom},
                        {"左右中央", Editing::Arrange::CenterX},     {"上下中央", Editing::Arrange::CenterY},
                        {"左右に等間隔", Editing::Arrange::SpreadX}, {"上下に等間隔", Editing::Arrange::SpreadY}};
                    for (const auto& [label, mode] : modes)
                    {
                        if (ImGui::MenuItem(label))
                        {
                            for (const auto& rect : Editing::Align(NodeRects(selection), mode))
                            {
                                Nodes::SetNodePosition(Nodes::NodeId(rect.Node), {rect.X, rect.Y});
                            }
                        }
                    }
                    ImGui::EndMenu();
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
                                     [](MaterialNodeKind candidate) {
                                         return palettePin ? paletteKinds.contains(static_cast<int>(candidate))
                                                           : Niagara::SupportsGraphNode(candidate) &&
                                                                 candidate != MaterialNodeKind::Output;
                                     }, kind))
            {
                if (const auto id = module.Graph.AddNode(kind, addPosition.x, addPosition.y))
                {
                    // 名前を選ぶまでの間も評価できるように、パラメーターは必ずある粒子の値を既定にする
                    if (kind == MaterialNodeKind::ScalarParameter || kind == MaterialNodeKind::VectorParameter ||
                        kind == MaterialNodeKind::ColorParameter)
                    {
                        module.Graph.FindNode(id)->Name =
                            kind == MaterialNodeKind::ScalarParameter   ? "Particles.NormalizedAge"
                            : kind == MaterialNodeKind::VectorParameter ? "Particles.Velocity"
                                                                        : "Particles.Color";
                    }
                    if (palettePin)
                    {
                        Editing::Attach(module.Graph, id, palettePin);
                    }
                    PlaceAndSelect(module.Graph, {id});
                    changed = true;
                }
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
