#pragma once

#include "graphui.h"
#include "rendering/field/fieldgraphauthoring.h"

#include <array>
#include <chrono>
#include <exception>
#include <future>
#include <numbers>
#include <optional>
#include <utility>

namespace FieldGraphWindow
{
    namespace Nodes = GraphUI::Nodes;
    namespace Author = UnifiedField::FieldGraphAuthoring;
    namespace Graph = UnifiedField::FieldGraph;
    using Graph::NodeId;
    using Graph::Op;
    using Graph::NoNode;

    namespace Detail
    {
        inline constexpr std::uintptr_t OutputNode = 1, OutputPin = 2, OutputWire = 3;
        inline constexpr ImU32 SurfaceColor = IM_COL32(96, 207, 188, 255);
        inline constexpr const char* MenuNames[] = {
            "Sphere / 球", "Box / 箱", "Rounded Box / 角丸箱", "Capsule / カプセル",
            "Plane / 平面", "Gyroid / ジャイロイド", "Union / 結合", "Difference / 差分"
        };
        inline constexpr const char* NodeNames[] = {"Sphere", "Box", "Rounded Box", "Capsule", "Plane",
                                                     "Gyroid", "Union", "Difference"};

        inline std::uintptr_t Id(NodeId id, unsigned lane = 0)
        {
            return (static_cast<std::uintptr_t>(id) << 3u) | lane;
        }
        inline NodeId Owner(std::uintptr_t id)
        {
            const auto value = id >> 3u;
            return value > 0 && value <= Author::MaxCanvasNodeId ? static_cast<NodeId>(value) : NoNode;
        }

        struct Result
        {
            Author::BakeTicket ticket;
            Author::BakeResult baked;
        };

        struct State
        {
            Author::Draft draft;
            Author::BakeSettings settings;
            Graph::Program compiled;
            std::optional<std::uint64_t> compiledRevision;
            std::optional<Author::BakeTicket> meshTicket;
            FieldSurface::Mesh mesh;
            std::future<Result> job;
            std::optional<Author::BakeTicket> activeTicket;
            Nodes::EditorContext* context = nullptr;
            NodeId pendingPosition = NoNode;
            NodeId selected = NoNode;
            int palette = 0;
            int fitInFrames = 2;
            int focusedFrame = -2;
            std::array<float, 3> placement{};
            FieldSurface::Vec3 previewCenter{};
            double previewRadius = 1.0;
            float previewYaw = 34.0f;
            std::string status;
            std::string error;
            bool showDiagnostic = false;

            State()
            {
                pendingPosition = draft.Add(Op::Sphere);
                draft.SelectOutput(pendingPosition);
            }
        };

        inline State& View()
        {
            static State state;
            return state;
        }

        class ContextScope
        {
          public:
            explicit ContextScope(Nodes::EditorContext* editor) : m_Previous(Nodes::GetCurrentEditor())
            {
                Nodes::SetCurrentEditor(editor);
            }
            ~ContextScope() { Nodes::SetCurrentEditor(m_Previous); }
            ContextScope(const ContextScope&) = delete;
            ContextScope& operator=(const ContextScope&) = delete;

          private:
            Nodes::EditorContext* m_Previous;
        };

        inline void ClearMesh(State& state)
        {
            state.mesh = {};
            state.meshTicket.reset();
        }

        inline void Err(State& state, const char* message)
        {
            state.error = message;
            state.status.clear();
        }

        inline void Ok(State& state, const char* message)
        {
            state.status = message;
            state.error.clear();
        }

        inline const char* CompileError(Graph::CompileStatus status)
        {
            switch (status)
            {
            case Graph::CompileStatus::MissingOutput: return "フィールド出力につないでください。";
            case Graph::CompileStatus::MissingInput: return "ノードの入力が未接続です。";
            case Graph::CompileStatus::Cycle: return "接続が循環しています。";
            case Graph::CompileStatus::InvalidParameter: return "形状の数値が無効です。";
            case Graph::CompileStatus::ProgramLimit:
            case Graph::CompileStatus::SourceLimit: return "ノード数の上限を超えています。";
            case Graph::CompileStatus::UnexpectedInput:
            case Graph::CompileStatus::TypeMismatch: return "このノードにはその入力を接続できません。";
            default: return "フィールドグラフの構成が無効です。";
            }
        }

        inline bool Compile(State& state)
        {
            const auto compiled = state.draft.Compile(state.compiled);
            if (compiled.Succeeded())
            {
                state.compiledRevision = state.draft.Revision();
                Ok(state, "コンパイル済み。ローカル範囲を指定して表面を生成できます。");
                return true;
            }
            state.compiledRevision.reset();
            ClearMesh(state);
            Err(state, CompileError(compiled.status));
            if (compiled.node != NoNode)
                state.error += " ノード #" + std::to_string(compiled.node);
            return false;
        }

        inline const char* BakeError(Author::BakeStatus status)
        {
            switch (status)
            {
            case Author::BakeStatus::OpenBoundary:
                return "形状が生成範囲の境界に触れています。範囲を広げるか、形状の演算で閉じてください。";
            case Author::BakeStatus::Empty: return "生成範囲に表面がありません。";
            case Author::BakeStatus::LimitExceeded: return "メッシュが予算 (8 MiB) を超えます。解像度を下げてください。";
            case Author::BakeStatus::InvalidSample: return "フィールド評価で無効な値が発生しました。";
            default: return "グラフまたは生成設定が無効です。";
            }
        }

        inline void StartBake(State& state)
        {
            if (state.job.valid())
                return;
            ClearMesh(state);
            if (state.compiledRevision != state.draft.Revision() && !Compile(state))
                return;
            try
            {
                const Author::BakeTicket ticket{state.draft.Revision(), state.settings};
                state.job = std::async(std::launch::async, [program = state.compiled, ticket] {
                    return Result{ticket, Author::Bake(program, ticket.settings)};
                });
                state.activeTicket = ticket;
                Ok(state, "CPUで表面を生成中です。編集を続けると古い結果は採用しません。");
            }
            catch (const std::exception&)
            {
                Err(state, "生成処理を開始できませんでした。");
            }
        }

        inline void PollBake(State& state)
        {
            if (!state.job.valid() || state.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return;
            const auto activeTicket = std::exchange(state.activeTicket, std::nullopt);
            try
            {
                auto result = state.job.get();
                if (!result.ticket.Matches(state.draft, state.settings))
                    return;
                if (result.baked.status != Author::BakeStatus::Ok)
                {
                    Err(state, BakeError(result.baked.status));
                    return;
                }
                state.mesh = std::move(result.baked.mesh);
                state.meshTicket = result.ticket;
                auto low = state.mesh.vertices.front().position, high = low;
                for (const auto& vertex : state.mesh.vertices)
                {
                    const auto p = vertex.position;
                    low = {(std::min)(low.x, p.x), (std::min)(low.y, p.y), (std::min)(low.z, p.z)};
                    high = {(std::max)(high.x, p.x), (std::max)(high.y, p.y), (std::max)(high.z, p.z)};
                }
                state.previewCenter = {0.5 * (low.x + high.x), 0.5 * (low.y + high.y), 0.5 * (low.z + high.z)};
                state.previewRadius = (std::max)(0.5 * std::hypot(high.x - low.x, high.y - low.y, high.z - low.z), .001);
                Ok(state, "生成した形状を確認してから、シーンへ追加できます。");
            }
            catch (const std::exception&)
            {
                if (activeTicket && activeTicket->Matches(state.draft, state.settings))
                    Err(state, "表面を生成できませんでした。");
            }
        }

        inline void Pin(std::uintptr_t id, Nodes::PinKind kind, const char* name, bool connected)
        {
            Nodes::BeginPin(Nodes::PinId(id), kind);
            if (kind == Nodes::PinKind::Input)
            {
                GraphVisuals::PinIcon(SurfaceColor, connected);
                ImGui::SameLine();
                ImGui::TextUnformatted(name);
            }
            else
            {
                ImGui::TextUnformatted(name);
                ImGui::SameLine(82.0f);
                GraphVisuals::PinIcon(SurfaceColor, connected);
            }
            Nodes::EndPin();
        }

        inline bool HasOutputLink(const Author::Draft& draft, NodeId id)
        {
            if (draft.Output() == id)
                return true;
            return std::ranges::any_of(draft.Nodes(), [id](const Graph::Node& node) {
                return node.first == id || node.second == id;
            });
        }

        inline bool IsOutPin(std::uintptr_t pin)
        {
            return Owner(pin) != NoNode && (pin & 7u) == 1;
        }

        inline void EditWires(State& state)
        {
            if (Nodes::BeginCreate(ImVec4(0.5f, 0.9f, 0.8f, 1), 2.0f))
            {
                Nodes::PinId from, to;
                if (Nodes::QueryNewLink(&from, &to) && from && to)
                {
                    auto a = from.Get(), b = to.Get();
                    if (IsOutPin(b))
                        std::swap(a, b);
                    const auto source = Owner(a);
                    const auto destination = Owner(b);
                    const unsigned lane = static_cast<unsigned>(b & 7u);
                    const auto* target = state.draft.Find(destination);
                    bool valid = false;
                    const char* message = "出力から入力に接続してください。";
                    if (IsOutPin(a) && state.draft.Find(source))
                    {
                        if (b == OutputPin)
                        {
                            valid = state.draft.Output() == NoNode;
                            message = "別の形状を出力するには既存のリンクを解除してください。";
                        }
                        else if (target && (lane == 2 || lane == 3))
                        {
                            const auto status = state.draft.CanConnect(source, destination, lane - 2);
                            valid = (lane == 2 ? target->first : target->second) == NoNode && status == Author::EditStatus::Applied;
                            message = status == Author::EditStatus::Cycle ? "循環する接続は作れません。"
                                      : "別の入力をつなぐ前に、既存のリンクを解除してください。";
                        }
                    }
                    if (valid)
                    {
                        if (Nodes::AcceptNewItem())
                        {
                            if (b == OutputPin)
                                state.draft.SelectOutput(source);
                            else
                                state.draft.Connect(source, destination, lane - 2);
                        }
                    }
                    else
                    {
                        Err(state, message);
                        Nodes::RejectNewItem(ImVec4(1, 0.35f, 0.32f, 1), 2.0f);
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
                        const auto id = link.Get();
                        if (id == OutputWire)
                            state.draft.SelectOutput(NoNode);
                        else if ((id & 7u) == 4 || (id & 7u) == 5)
                            state.draft.Disconnect(Owner(id), static_cast<unsigned>(id & 7u) - 4);
                    }
                }
                Nodes::NodeId node;
                while (Nodes::QueryDeletedNode(&node))
                {
                    if (node.Get() == OutputNode)
                        Nodes::RejectDeletedItem();
                    else if (Nodes::AcceptDeletedItem())
                        state.draft.Remove(Owner(node.Get()));
                }
            }
            Nodes::EndDelete();
        }

        inline void Canvas(State& state)
        {
            const bool opened = state.context == nullptr;
            if (opened)
            {
                Nodes::Config config;
                config.SettingsFile = nullptr;
                config.CanvasSizeMode = Nodes::CanvasSizeMode::CenterOnly;
                state.context = Nodes::CreateEditor(&config);
                if (!state.context)
                {
                    Err(state, "ノードキャンバスを初期化できませんでした。");
                    return;
                }
                state.fitInFrames = 2;
                state.pendingPosition = state.draft.Output();
            }
            const ContextScope context(state.context);
            GraphVisuals::PushCanvasStyle();
            const float canvasHeight = std::clamp(ImGui::GetContentRegionAvail().y * .52f, 180.0f, 325.0f);
            Nodes::Begin("##FieldGraphCanvas", ImVec2(0, canvasHeight));
            GraphUI::SetCanvasFontDensity(GraphUI::CanvasFontDensity());
            Nodes::EnableShortcuts(!ImGui::GetIO().WantTextInput);
            if (opened)
                Nodes::SetNodePosition(Nodes::NodeId(OutputNode), {265, 30});
            const auto pending = std::exchange(state.pendingPosition, NoNode);
            if (state.draft.Find(pending))
            {
                const unsigned row = static_cast<unsigned>(state.draft.Nodes().size() - 1) % 4u;
                const unsigned column = static_cast<unsigned>(state.draft.Nodes().size() - 1) / 4u;
                Nodes::SetNodePosition(Nodes::NodeId(Id(pending)), {20.0f + column * 190.0f, 30.0f + row * 95.0f});
            }

            for (const auto& node : state.draft.Nodes())
            {
                const auto id = Nodes::NodeId(Id(node.id));
                const bool binary = Author::IsBinary(node.op);
                const ImU32 color = binary ? IM_COL32(139, 100, 186, 255) : IM_COL32(51, 127, 120, 255);
                Nodes::BeginNode(id);
                GraphVisuals::HeaderText(NodeNames[static_cast<std::size_t>(node.op)], IM_COL32_WHITE);
                const auto bottom = ImGui::GetItemRectMax().y;
                ImGui::TextDisabled("#%u", node.id);
                if (binary)
                {
                    Pin(Id(node.id, 2), Nodes::PinKind::Input, "A", node.first != NoNode);
                    Pin(Id(node.id, 3), Nodes::PinKind::Input, "B", node.second != NoNode);
                }
                Pin(Id(node.id, 1), Nodes::PinKind::Output, "SDF", HasOutputLink(state.draft, node.id));
                Nodes::EndNode();
                GraphVisuals::DrawHeader(id, bottom, color);
            }
            const auto output = Nodes::NodeId(OutputNode);
            Nodes::BeginNode(output);
            GraphVisuals::HeaderText("フィールド出力", IM_COL32_WHITE);
            const auto bottom = ImGui::GetItemRectMax().y;
            Pin(OutputPin, Nodes::PinKind::Input, "SDF", state.draft.Output() != NoNode);
            Nodes::EndNode();
            GraphVisuals::DrawHeader(output, bottom, IM_COL32(86, 96, 111, 255));
            const ImVec4 wireColor = ImGui::ColorConvertU32ToFloat4(SurfaceColor);
            for (const auto& node : state.draft.Nodes())
            {
                if (node.first != NoNode)
                    Nodes::Link(Nodes::LinkId(Id(node.id, 4)), Nodes::PinId(Id(node.first, 1)), Nodes::PinId(Id(node.id, 2)), wireColor);
                if (node.second != NoNode)
                    Nodes::Link(Nodes::LinkId(Id(node.id, 5)), Nodes::PinId(Id(node.second, 1)), Nodes::PinId(Id(node.id, 3)), wireColor);
            }
            if (state.draft.Output() != NoNode)
                Nodes::Link(Nodes::LinkId(OutputWire), Nodes::PinId(Id(state.draft.Output(), 1)), Nodes::PinId(OutputPin), wireColor);

            EditWires(state);
            if (state.draft.Find(pending))
            {
                Nodes::SelectNode(Nodes::NodeId(Id(pending)));
                // Reframe after the new node has a measured size. Otherwise a
                // zoom fitted to the old graph can leave its pins off-canvas.
                state.fitInFrames = 2;
            }
            if (state.fitInFrames > 0 && --state.fitInFrames == 0)
                Nodes::NavigateToContent(0.0f);
            std::array<Nodes::NodeId, Graph::MaxProgramNodes + 1> selection{};
            const int count = Nodes::GetSelectedNodes(selection.data(), static_cast<int>(selection.size()));
            state.selected = count == 1 && selection[0].Get() != OutputNode ? Owner(selection[0].Get()) : NoNode;
            Nodes::End();
            GraphUI::SetCanvasFontDensity(1.0f);
            Nodes::PopStyleColor(6);
        }

        inline void Properties(State& state)
        {
            const auto* selected = state.draft.Find(state.selected);
            if (!selected)
                return;
            auto node = *selected;
            ImGui::PushID(static_cast<int>(node.id));
            ImGui::SeparatorText(NodeNames[static_cast<std::size_t>(node.op)]);
            if (Author::IsBinary(node.op))
            {
                ImGui::BeginDisabled(node.first == NoNode);
                if (ImGui::SmallButton("入力Aを外す"))
                    state.draft.Disconnect(node.id, 0);
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(node.second == NoNode);
                if (ImGui::SmallButton("入力Bを外す"))
                    state.draft.Disconnect(node.id, 1);
                ImGui::EndDisabled();
            }
            else
            {
                const double speed = .025;
                const auto positionLabel = node.op == Op::Plane ? "基準点" : node.op == Op::Capsule ? "端点 A" : "中心";
                bool changed = ImGui::DragScalarN(positionLabel, ImGuiDataType_Double, node.a.data(), 3, static_cast<float>(speed));
                if (node.op == Op::Box || node.op == Op::RoundedBox)
                    changed |= ImGui::DragScalarN("半幅 (XYZ)", ImGuiDataType_Double, node.b.data(), 3, static_cast<float>(speed));
                if (node.op == Op::Sphere || node.op == Op::RoundedBox || node.op == Op::Capsule)
                    changed |= ImGui::DragScalar("半径", ImGuiDataType_Double, &node.a[3], static_cast<float>(speed));
                if (node.op == Op::Capsule)
                    changed |= ImGui::DragScalarN("端点 B", ImGuiDataType_Double, node.b.data(), 3, static_cast<float>(speed));
                if (node.op == Op::Plane)
                    changed |= ImGui::DragScalarN("法線 (XYZ)", ImGuiDataType_Double, node.b.data(), 3, static_cast<float>(speed));
                if (node.op == Op::Gyroid)
                {
                    changed |= ImGui::DragScalar("角周波数", ImGuiDataType_Double, &node.a[3], static_cast<float>(speed));
                    changed |= ImGui::DragScalar("等値面", ImGuiDataType_Double, &node.b[0], static_cast<float>(speed));
                }
                if (changed)
                    state.draft.SetParameters(node.id, node.a, node.b, node.material);
            }
            ImGui::BeginDisabled(state.draft.Output() == node.id);
            if (ImGui::SmallButton("出力に設定"))
                state.draft.SelectOutput(node.id);
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("選択ノードを削除"))
                state.draft.Remove(node.id);
            ImGui::PopID();
        }

        inline void Preview(State& state)
        {
            ImGui::SeparatorText("生成済みの形状");
            ImGui::SliderFloat("プレビュー角度", &state.previewYaw, -180.0f, 180.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
            const float width = std::clamp(ImGui::GetContentRegionAvail().x, 1.0f, 460.0f);
            constexpr float height = 168;
            const auto top = ImGui::GetCursorScreenPos();
            const ImVec2 max(top.x + width, top.y + height);
            auto* draw = ImGui::GetWindowDrawList();
            draw->AddRectFilled(top, max, IM_COL32(19, 27, 33, 255), 4);
            draw->PushClipRect(top, max, true);
            const auto center = state.previewCenter;
            const double scale = .46 * (std::min)(width, height) / state.previewRadius;
            if (!std::isfinite(state.previewYaw))
                state.previewYaw = 34;
            const double angle = state.previewYaw * (std::numbers::pi / 180.0);
            const double s = std::sin(angle), c = std::cos(angle);
            const auto screen = [&](std::uint32_t index) {
                const auto p = state.mesh.vertices[index].position;
                const double x = p.x - center.x, y = p.y - center.y, z = p.z - center.z;
                return ImVec2(top.x + .5f * width + static_cast<float>((c * x + s * z) * scale),
                              top.y + .5f * height - static_cast<float>((.91 * y - .414 * (c * z - s * x)) * scale));
            };
            const auto count = state.mesh.indices.size() / 3;
            constexpr std::size_t maxFaces = 1800;
            const std::size_t stride = (std::max)(std::size_t{1}, (count + maxFaces - 1) / maxFaces);
            for (std::size_t i = 0; i < count; i += stride)
            {
                const auto* tri = state.mesh.indices.data() + i * 3;
                draw->AddTriangle(screen(tri[0]), screen(tri[1]), screen(tri[2]), IM_COL32(113, 207, 187, 118));
            }
            draw->PopClipRect();
            ImGui::Dummy({width, height});
            ImGui::TextDisabled("頂点 %zu / 三角形 %zu (ワイヤ表示は最大 %zu 面)",
                                state.mesh.vertices.size(), count, maxFaces);
        }
    }

    inline bool HasFocus()
    {
        return ImGui::GetCurrentContext() && Detail::View().focusedFrame >= ImGui::GetFrameCount() - 1;
    }

    inline void Shutdown()
    {
        auto& state = Detail::View();
        if (state.job.valid())
            state.job.wait(); // CPU-only worker; no rendering queue is needed.
        if (state.context)
        {
            if (Nodes::GetCurrentEditor() == state.context)
                Nodes::SetCurrentEditor(nullptr);
            Nodes::DestroyEditor(std::exchange(state.context, nullptr));
        }
        state = Detail::State{};
    }

    template<class PlaceMesh> void Draw(PlaceMesh&& placeMesh, bool sceneEditable)
    {
        auto& state = Detail::View();
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows))
            state.focusedFrame = ImGui::GetFrameCount();
        Detail::PollBake(state);
        const auto revision = state.draft.Revision();
        ImGui::TextDisabled("このグラフはセッション中だけ保持します。配置した形状はシーンに保存できます。");
        ImGui::TextDisabled("配置後は標準メッシュとしてマテリアルを設定できます。");
        {
            GraphUI::ToolbarScope toolbar;
            ImGui::SetNextItemWidth(180);
            ImGui::Combo("##FieldGraphPalette", &state.palette, Detail::MenuNames, IM_ARRAYSIZE(Detail::MenuNames));
            ImGui::SameLine();
            ImGui::BeginDisabled(state.draft.Nodes().size() >= Graph::MaxProgramNodes);
            if (GraphUI::IconButton("FieldAddNode", VectorIcons::Icon::Add, "ノード追加"))
                state.pendingPosition = state.draft.Add(static_cast<Op>(state.palette));
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(state.draft.Output() == NoNode);
            if (ImGui::SmallButton("出力を外す"))
                state.draft.SelectOutput(NoNode);
            ImGui::EndDisabled();
        }

        Detail::Canvas(state);
        Detail::Properties(state);
        const auto previousSettings = state.settings;
        int cells = static_cast<int>(state.settings.cells);
        const auto minCells = static_cast<int>(Author::MinCells), maxCells = static_cast<int>(Author::MaxCells);
        ImGui::SliderInt("一辺のセル数##FieldGraph", &cells, minCells, maxCells, "%d", ImGuiSliderFlags_AlwaysClamp);
        state.settings.cells = static_cast<std::uint32_t>(std::clamp(cells, minCells, maxCells));
        ImGui::SliderScalar("生成範囲 ±##FieldGraph", ImGuiDataType_Double, &state.settings.halfExtent,
                            &Author::MinHalfExtent, &Author::MaxHalfExtent, "%.1f", ImGuiSliderFlags_AlwaysClamp);
        if (!(state.settings.halfExtent >= Author::MinHalfExtent && state.settings.halfExtent <= Author::MaxHalfExtent))
            state.settings.halfExtent = previousSettings.halfExtent;
        if (state.draft.Revision() != revision || state.settings != previousSettings)
        {
            if (state.draft.Revision() != revision)
                state.compiledRevision.reset();
            Detail::ClearMesh(state);
            Detail::Ok(state, "設定が変わりました。もう一度表面を生成してください。");
        }

        if (GraphUI::IconButton("FieldCompile", VectorIcons::Icon::Compile, "コンパイル",
                                state.compiledRevision != state.draft.Revision()))
            Detail::Compile(state);
        ImGui::SameLine();
        ImGui::BeginDisabled(state.job.valid());
        if (ImGui::Button("表面を生成 (CPU)##FieldGraph"))
            Detail::StartBake(state);
        ImGui::EndDisabled();
        if (state.job.valid())
        {
            ImGui::SameLine();
            ImGui::TextDisabled("計算中…");
        }

        if (state.meshTicket && state.meshTicket->Matches(state.draft, state.settings) && !state.mesh.indices.empty())
        {
            Detail::Preview(state);
            ImGui::DragFloat3("配置位置 (XYZ)##FieldGraph", state.placement.data(), .1f);
            const bool canPlace = sceneEditable &&
                std::ranges::all_of(state.placement, [](float value) { return std::isfinite(value); });
            ImGui::BeginDisabled(!canPlace);
            if (ImGui::Button("シーンにメッシュを追加##FieldGraph") && canPlace)
            {
                if (placeMesh(state.mesh, "Field Graph", state.placement.data()))
                    Detail::Ok(state, "メッシュを追加しました。シーンの操作履歴から元に戻せます。");
                else
                    Detail::Err(state, "メッシュを追加できませんでした。シーンは変更していません。");
            }
            ImGui::EndDisabled();
            if (!sceneEditable)
                ImGui::TextDisabled("シーンへの追加は再生停止中のみ使えます。");
        }

        GraphUI::StatusInfo status;
        status.Dirty = true; // This session-only graph has no persistent document yet.
        status.NodeCount = static_cast<int>(state.draft.Nodes().size());
        status.LinkCount = state.draft.Output() != NoNode;
        for (const auto& node : state.draft.Nodes())
            status.LinkCount += static_cast<int>(node.first != NoNode) + static_cast<int>(node.second != NoNode);
        if (state.compiledRevision == state.draft.Revision())
            status.Cost = "実行 " + std::to_string(state.compiled.Nodes().size()) + " ノード";
        status.Errors = !state.error.empty();
        status.Message = state.status;
        status.Error = state.error;
        if (GraphUI::StatusBar(status))
            state.showDiagnostic = !state.showDiagnostic;
        if (state.showDiagnostic && !state.error.empty())
            ImGui::TextWrapped("%s", state.error.c_str());
    }
}
