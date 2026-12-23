#include "pch.h"
#include "editorpreferences.h"
#include "niagarawindow.h"
#include "imguimanager.h"
#include "editorworkspace.h"
#include "niagaragraph.h"
#include "graphvisuals.h"
#include "graphui.h"
#include "timelinewidgets.h"
#include "niagararenderer.h"
#include "../effects/niagarascene.h"
#include "proceduralio.h"
#include "materialmanager.h"
#include "../../External/imgui-node-editor/imgui_node_editor.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <optional>

namespace
{
    namespace Nodes = ax::NodeEditor;
    using namespace Niagara;
    constexpr wchar_t assetFilter[] = L"Niagara (*.naiagara)\0*.naiagara\0";

    // Niagaraウィンドウ内だけに適用し、他のエディターのテーマを変えない。
    struct EditorStyle
    {
        ImGuiDir OriginalMenuButtonPosition;

        EditorStyle() : OriginalMenuButtonPosition(ImGui::GetStyle().WindowMenuButtonPosition)
        {
            // 折り畳み機能を保ったまま、左の矢印を右側の最小化ボタンに置き換える。
            ImGui::GetStyle().WindowMenuButtonPosition = ImGuiDir_None;
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6, 6});
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {6, 3});
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, {6, 4});
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 0.0f);
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 2.0f);
            ImGui::PushStyleColor(ImGuiCol_WindowBg, {0.075f, 0.075f, 0.075f, 1});
            ImGui::PushStyleColor(ImGuiCol_ChildBg, {0.105f, 0.105f, 0.105f, 1});
            ImGui::PushStyleColor(ImGuiCol_Border, {0.04f, 0.04f, 0.04f, 1});
            ImGui::PushStyleColor(ImGuiCol_FrameBg, {0.055f, 0.055f, 0.055f, 1});
            ImGui::PushStyleColor(ImGuiCol_Header, {0.19f, 0.19f, 0.19f, 1});
            ImGui::PushStyleColor(ImGuiCol_HeaderHovered, {0.25f, 0.29f, 0.34f, 1});
            ImGui::PushStyleColor(ImGuiCol_HeaderActive, {0.12f, 0.32f, 0.54f, 1});
            ImGui::PushStyleColor(ImGuiCol_Button, {0.19f, 0.19f, 0.19f, 1});
            ImGui::PushStyleColor(ImGuiCol_Tab, {0.10f, 0.10f, 0.10f, 1});
            ImGui::PushStyleColor(ImGuiCol_TabSelected, {0.19f, 0.19f, 0.19f, 1});
            ImGui::PushStyleColor(ImGuiCol_CheckMark, {0.08f, 0.52f, 0.95f, 1});
        }

        ~EditorStyle()
        {
            ImGui::GetStyle().WindowMenuButtonPosition = OriginalMenuButtonPosition;
            ImGui::PopStyleColor(11);
            ImGui::PopStyleVar(5);
        }
    };

    void PanelTitle(const char* title)
    {
        const auto min = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetFrameHeight();
        ImGui::GetWindowDrawList()->AddRectFilled(min, {min.x + ImGui::GetContentRegionAvail().x, min.y + height},
                                                  IM_COL32(43, 43, 43, 255));
        ImGui::SetCursorScreenPos({min.x + 7, min.y + ImGui::GetStyle().FramePadding.y});
        ImGui::TextUnformatted(title);
        ImGui::SetCursorScreenPos({min.x, min.y + height + 6});
    }

    // 見出しの右端に小さなボタン（hideLabel）を置く。押されたら true（呼び出し側でパネルを隠す）
    bool PanelTitle(const char* title, const char* hideLabel, const char* hideTooltip)
    {
        const auto min = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        PanelTitle(title);
        const auto after = ImGui::GetCursorScreenPos();
        const float size = ImGui::GetFrameHeight();
        ImGui::SetCursorScreenPos({min.x + width - size, min.y});
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        const bool pressed = ImGui::Button(hideLabel, {size, size});
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", hideTooltip);
        ImGui::SetCursorScreenPos(after);
        return pressed;
    }

    struct Document
    {
        System Data;
        System Applied;
        std::filesystem::path Path;
        std::filesystem::path PendingPath;
        std::vector<System> Undo, Redo;
        std::optional<System> EditStart;
        Runtime Preview;
        Nodes::EditorContext* GraphContext = nullptr;
        Nodes::EditorContext* OverviewContext = nullptr;
        bool RestoreOverview = true;
        uint64_t SelectedEmitter = 0, SelectedModule = 0, GraphModule = 0;
        bool Loaded = false, Dirty = false, Playing = true;
        bool Focused = false, PendingQuit = false;
        bool PendingClose = false, PendingNew = false, ConfirmSwitch = false;
        bool ShowGrid = true, Snap = true, RuntimeDirty = false, GraphView = false;
        // レイアウト：左（プレビュー / パラメーター）、右（選択）、下段（タイムライン）の表示。最大化でグラフだけにする
        bool ShowLeft = true, ShowRight = true, ShowBottom = true, Maximized = false, ShowMinimap = true, ShowGraphValues = true;
        bool SelectOverviewTab = false; // パンくずリストから「システム概要」へ戻る
        float Yaw = 0.5f, Pitch = 0.25f, Distance = 8.0f, Speed = 1.0f;
        DirectX::XMFLOAT3 Target{0, 1, 0};
        DirectX::XMFLOAT4 Background{0.025f, 0.028f, 0.035f, 1};
        int LastUpdateFrame = -1, LastDrawFrame = -1;
        float PixelsPerSecond = 80.0f, ViewStart = 0.0f;
        float IntervalStart = 0.0f, IntervalEnd = 0.0f, IntervalMouse = 0.0f;
        int IntervalEdge = 0;
        ImGuiTextFilter ParameterFilter;
        std::string ParameterNameBeforeEdit;
        size_t ParameterNameIndex = 0;
        ImGuiID ParameterNameInput = 0;
        std::string Diagnostic, Status;
    };

    Document document;

    struct WindowState
    {
        bool Maximized = false;
        bool Minimized = false;
        bool ApplyGeometry = false;
        ImVec2 RestorePosition{};
        ImVec2 RestoreSize{};
    };

    WindowState windowState;

    void ApplyWindowGeometry()
    {
        if (windowState.Maximized)
        {
            const auto* viewport = ImGui::GetMainViewport();
            ImGui::SetNextWindowPos(viewport->WorkPos);
            ImGui::SetNextWindowSize(viewport->WorkSize);
        }
        else if (windowState.ApplyGeometry)
        {
            ImGui::SetNextWindowPos(windowState.RestorePosition);
            ImGui::SetNextWindowSize(windowState.RestoreSize);
        }
        windowState.ApplyGeometry = false;
        ImGui::SetNextWindowCollapsed(windowState.Minimized);
    }

    void DrawWindowControls()
    {
        auto* window = ImGui::GetCurrentWindow();
        const ImRect title = window->TitleBarRect();
        const float size = title.GetHeight() - 2.0f;
        if (size <= 0 || title.GetWidth() < size * 5)
        {
            return;
        }
        const float right = title.Max.x - ImGui::GetStyle().FramePadding.x - ImGui::GetFontSize() - 6;
        auto* draw = window->DrawList;
        const auto previousClip = window->ClipRect;
        window->ClipRect = title;
        draw->PushClipRect(title.Min, title.Max, false);
        for (int control = 0; control < 2; ++control)
        {
            const float x = right - size * (2 - control);
            const ImRect rect({x, title.Min.y + 1}, {x + size, title.Max.y - 1});
            const ImGuiID id = window->GetID(control == 0 ? "##MinimizeNiagara" : "##MaximizeNiagara");
            bool hovered = false;
            bool held = false;
            ImGui::ItemAdd(rect, id);
            const bool pressed = ImGui::ButtonBehavior(rect, id, &hovered, &held);
            if (hovered || held)
            {
                draw->AddRectFilled(rect.Min, rect.Max,
                                    ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered));
            }
            const auto center = rect.GetCenter();
            const float half = size * 0.22f;
            const auto color = ImGui::GetColorU32(ImGuiCol_Text);
            if (control == 0)
            {
                draw->AddLine({center.x - half, center.y + half * 0.5f}, {center.x + half, center.y + half * 0.5f},
                              color, 1.5f);
            }
            else
            {
                if (windowState.Maximized)
                {
                    draw->AddRect({center.x - half + 3, center.y - half - 3},
                                  {center.x + half + 3, center.y + half - 3}, color);
                }
                draw->AddRect({center.x - half, center.y - half}, {center.x + half, center.y + half}, color);
            }
            if (hovered)
            {
                ImGui::SetTooltip("%s", control == 0 ? (windowState.Minimized ? "展開" : "最小化")
                                                     : (windowState.Maximized ? "元のサイズに戻す" : "最大化"));
            }
            if (pressed && control == 0)
            {
                windowState.Minimized = !windowState.Minimized;
            }
            else if (pressed)
            {
                if (!windowState.Maximized)
                {
                    windowState.RestorePosition = window->Pos;
                    windowState.RestoreSize = window->SizeFull;
                }
                windowState.Maximized = !windowState.Maximized;
                windowState.Minimized = false;
                windowState.ApplyGeometry = true;
            }
        }
        draw->PopClipRect();
        window->ClipRect = previousClip;
    }

    void ClearGraphContext()
    {
        if (document.GraphContext)
        {
            Nodes::DestroyEditor(document.GraphContext);
            document.GraphContext = nullptr;
        }
        document.GraphModule = 0;
    }

    Emitter* SelectedEmitter()
    {
        for (auto& emitter : document.Data.Emitters)
        {
            if (emitter.Id == document.SelectedEmitter)
            {
                return &emitter;
            }
        }
        return nullptr;
    }

    Module* SelectedModule()
    {
        auto* emitter = SelectedEmitter();
        auto& modules = emitter ? emitter->Modules : document.Data.Modules;
        for (auto& module : modules)
        {
            if (module.Id == document.SelectedModule)
            {
                return &module;
            }
        }
        return nullptr;
    }

    void SelectFirst()
    {
        document.SelectedEmitter = document.Data.Emitters.empty() ? 0 : document.Data.Emitters.front().Id;
        document.SelectedModule = 0;
        ClearGraphContext();
        document.RestoreOverview = true;
    }

    void RefreshRuntime()
    {
        if (!Validate(document.Data, document.Diagnostic))
        {
            document.Status = "編集内容は未適用です。最後に成功した状態を表示しています。";
            return;
        }
        const float time = document.Preview.Time();
        document.Applied = document.Data;
        document.Preview.Reset(document.Applied);
        document.Preview.Seek((std::min)(time, document.Data.Duration));
        document.Status.clear();
    }

    void FinishEdit()
    {
        if (document.EditStart)
        {
            document.Undo.push_back(std::move(*document.EditStart));
            if (document.Undo.size() > 64)
            {
                document.Undo.erase(document.Undo.begin());
            }
            document.EditStart.reset();
        }
    }

    void History(bool redo)
    {
        FinishEdit();
        auto& source = redo ? document.Redo : document.Undo;
        auto& target = redo ? document.Undo : document.Redo;
        if (source.empty())
        {
            return;
        }
        target.push_back(document.Data);
        document.Data = std::move(source.back());
        source.pop_back();
        document.Dirty = true;
        ClearGraphContext();
        document.RestoreOverview = true;
        RefreshRuntime();
    }

    bool SaveDocument(bool saveAs = false)
    {
        auto path = document.Path;
        if (saveAs || path.empty())
        {
            if (!ProceduralIO::SaveFileDialog(assetFilter, L"naiagara", L"NewNiagara.naiagara", path))
            {
                return false;
            }
        }
        FinishEdit();
        if (!Save(path, document.Data, document.Diagnostic))
        {
            return false;
        }
        document.Path = path;
        document.Dirty = false;
        document.Status = "保存しました。";
        return true;
    }

    void LoadDocument(const std::filesystem::path& path)
    {
        System data;
        if (!Load(path, data, document.Diagnostic))
        {
            return;
        }
        document.Data = std::move(data);
        document.Path = path;
        document.Undo.clear();
        document.Redo.clear();
        document.EditStart.reset();
        document.Loaded = true;
        document.Dirty = false;
        document.Applied = document.Data;
        document.Preview.Reset(document.Applied);
        document.Status = "読み込みました。";
        SelectFirst();
    }

    void NewDocument()
    {
        document.Data = MakeDefaultSystem();
        document.Path.clear();
        document.Undo.clear();
        document.Redo.clear();
        document.EditStart.reset();
        document.Loaded = true;
        document.Dirty = true;
        document.Applied = document.Data;
        document.Preview.Reset(document.Applied);
        document.Diagnostic.clear();
        SelectFirst();
    }

    void ConfirmPending(bool* open)
    {
        if (document.ConfirmSwitch)
        {
            ImGui::OpenPopup("変更を保存しますか？##Niagara");
            document.ConfirmSwitch = false;
        }
        if (ImGui::BeginPopupModal("変更を保存しますか？##Niagara", nullptr, ImGuiWindowFlags_AlwaysAutoResize))
        {
            ImGui::TextUnformatted("編集中のNiagaraシステムに未保存の変更があります。");
            const bool save = ImGui::Button("保存して続行");
            ImGui::SameLine();
            const bool discard = ImGui::Button("破棄して続行");
            ImGui::SameLine();
            const bool cancel = ImGui::Button("キャンセル");
            if (discard || (save && SaveDocument()))
            {
                if (discard && (document.PendingQuit || document.PendingClose))
                {
                    document.Dirty = false;
                    document.Loaded = false;
                    document.Path.clear();
                    ClearGraphContext();
                }
                if (document.PendingQuit)
                {
                    document.Dirty = false;
                    document.PendingQuit = false;
                    ImGuiManager::RequestQuit();
                }
                else if (document.PendingClose)
                {
                    *open = false;
                }
                else if (document.PendingNew)
                {
                    NewDocument();
                }
                else
                {
                    LoadDocument(document.PendingPath);
                }
                document.PendingClose = document.PendingNew = document.PendingQuit = false;
                document.PendingPath.clear();
                ImGui::CloseCurrentPopup();
            }
            else if (cancel)
            {
                document.PendingClose = document.PendingNew = document.PendingQuit = false;
                document.PendingPath.clear();
                ImGui::CloseCurrentPopup();
            }
            if (!document.Diagnostic.empty())
            {
                ImGui::TextWrapped("%s", document.Diagnostic.c_str());
            }
            ImGui::EndPopup();
        }
    }

    float DisplayTime()
    {
        const float time = document.Preview.Time();
        if (document.Applied.Loop && document.Applied.Duration > 0.0f)
        {
            return std::fmod(time, document.Applied.Duration);
        }
        return (std::min)(time, document.Applied.Duration);
    }

    void Seek(float time)
    {
        document.Playing = false;
        document.Preview.Seek((std::clamp)(time, 0.0f, document.Data.Duration));
    }

    void RequestNewDocument()
    {
        if (document.Dirty)
        {
            document.PendingNew = document.ConfirmSwitch = true;
        }
        else
        {
            NewDocument();
        }
    }

    void RequestOpenDocument()
    {
        std::filesystem::path path;
        if (ProceduralIO::OpenFileDialog(assetFilter, path))
        {
            NiagaraWindow::Open(path);
        }
    }

    void DrawToolbar()
    {
        {
            GraphUI::ToolbarScope toolbar;
            using VectorIcons::Icon;
            if (!document.Loaded)
            {
                if (GraphUI::IconButton("New", Icon::Add, "新規"))
                {
                    RequestNewDocument();
                }
                GraphUI::ContinueToolbar();
                if (GraphUI::IconButton("Open", Icon::Browse, "開く"))
                {
                    RequestOpenDocument();
                }
                return;
            }
            if (GraphUI::IconButton("Save", Icon::Save, "保存", document.Dirty))
            {
                SaveDocument();
            }
            ImGui::SetItemTooltip("保存 (Ctrl+S)。新規 / 開く / 別名で保存は「ファイル」メニューにあります");
            GraphUI::ToolbarDivider();
            ImGui::BeginDisabled(document.Undo.empty() && !document.EditStart);
            if (GraphUI::IconButton("Undo", Icon::Undo, ""))
            {
                History(false);
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("元に戻す (Ctrl+Z)");
            GraphUI::ContinueToolbar();
            ImGui::BeginDisabled(document.Redo.empty());
            if (GraphUI::IconButton("Redo", Icon::Redo, ""))
            {
                History(true);
            }
            ImGui::EndDisabled();
            ImGui::SetItemTooltip("やり直す (Ctrl+Y)");
            GraphUI::ToolbarDivider();
            if (GraphUI::IconButton("Place", Icon::Niagara, "シーンへ配置", false, IM_COL32(236, 120, 40, 255)))
            {
                if ((!document.Dirty && !document.Path.empty()) || SaveDocument())
                {
                    ImGuiManager::PlaceNiagaraAsset(document.Path);
                }
            }
            ImGui::SetItemTooltip("保存してから、このシステムをシーンに置きます");
        }
        // 右端：ファイル名（未保存なら *）
        const auto filename = document.Path.empty() ? std::string("未保存のシステム")
                                                    : ProceduralIO::ToUtf8(document.Path.filename());
        const std::string label = filename + (document.Dirty ? " *" : "");
        ImGui::SameLine();
        const float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        const float x = right - ImGui::CalcTextSize(label.c_str()).x - 6.0f;
        if (x > ImGui::GetCursorPosX())
        {
            ImGui::SetCursorPosX(x);
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%s", label.c_str());
    }

    bool DrawParameters()
    {
        bool changed = false;
        PanelTitle("パラメーター");
        document.ParameterFilter.Draw("検索", -1.0f);
        if (ImGui::Button("パラメーターを追加"))
        {
            Parameter parameter;
            unsigned int suffix = 1;
            do
            {
                parameter.Name = "User.Parameter" + std::to_string(suffix++);
            } while (std::any_of(document.Data.Parameters.begin(), document.Data.Parameters.end(),
                                 [&](const auto& existing) {
                                     return existing.Name == parameter.Name;
                                 }));
            document.Data.Parameters.push_back(std::move(parameter));
            changed = true;
        }
        int remove = -1;
        const char* scopes[] = {"User Exposed", "System Attributes", "Emitter Attributes", "Particle Attributes"};
        for (int group = 0; group < 4; ++group)
        {
            if (!EditorPreferences::SectionHeader(scopes[group], ImGuiTreeNodeFlags_DefaultOpen))
            {
                continue;
            }
            for (size_t index = 0; index < document.Data.Parameters.size(); ++index)
            {
                auto& parameter = document.Data.Parameters[index];
                // 名前を編集中の行だけは、入力途中で検索条件に合わなくなっても表示し続ける。
                const bool editingName = document.ParameterNameInput && document.ParameterNameIndex == index &&
                                         ImGui::GetActiveID() == document.ParameterNameInput;
                if (static_cast<int>(parameter.Scope) != group ||
                    (!editingName && !document.ParameterFilter.PassFilter(parameter.Name.c_str())))
                {
                    continue;
                }
                ImGui::PushID(static_cast<int>(index));
                const auto typeColor = parameter.Type == ParameterType::Bool ? IM_COL32(190, 40, 40, 255)
                                       : parameter.Type == ParameterType::Int
                                           ? IM_COL32(40, 185, 165, 255)
                                           : GraphVisuals::TypeColor(static_cast<MaterialGraphType>(
                                                 (std::clamp)(static_cast<int>(parameter.Type) - 1, 1, 4)));
                GraphVisuals::PinIcon(typeColor, true);
                ImGui::SameLine(0, 4);
                if (ImGui::TreeNodeEx("Parameter", ImGuiTreeNodeFlags_DefaultOpen, "%s", parameter.Name.c_str()))
                {
                    char name[257]{};
                    snprintf(name, sizeof(name), "%s", parameter.Name.c_str());
                    ImGui::SetNextItemWidth(-1);
                    const bool nameEdited = ImGui::InputText("##Name", name, sizeof(name));
                    if (ImGui::IsItemActivated())
                    {
                        document.ParameterNameBeforeEdit = parameter.Name;
                        document.ParameterNameIndex = index;
                        document.ParameterNameInput = ImGui::GetItemID();
                    }
                    if (nameEdited && parameter.Name != name)
                    {
                        if (RenameParameter(document.Data, index, name))
                        {
                            changed = true;
                        }
                        else
                        {
                            // 重複名などを一文字ずつ入力しても、直前の接頭辞を名前として残さない。
                            if (parameter.Name != document.ParameterNameBeforeEdit)
                            {
                                changed |= RenameParameter(document.Data, index, document.ParameterNameBeforeEdit);
                            }
                            ImGui::SetTooltip("空欄・重複名・予約名は使えません。現在の名前: %s", parameter.Name.c_str());
                        }
                    }
                    int type = static_cast<int>(parameter.Type);
                    ImGui::SetNextItemWidth(-1);
                    if (ImGui::Combo("##Type", &type, "Bool\0Int\0Float\0Vector2\0Vector3\0Vector4\0Color\0"))
                    {
                        parameter.Type = static_cast<ParameterType>(type);
                        changed = true;
                    }
                    int scope = static_cast<int>(parameter.Scope);
                    if (ImGui::Combo("スコープ", &scope, "User\0System\0Emitter\0Particles\0"))
                    {
                        parameter.Scope = static_cast<ParameterScope>(scope);
                        changed = true;
                    }
                    switch (parameter.Type)
                    {
                        case ParameterType::Bool: {
                            bool value = parameter.Value[0] != 0.0f;
                            if (ImGui::Checkbox("値", &value))
                            {
                                parameter.Value[0] = value ? 1.0f : 0.0f;
                                changed = true;
                            }
                            break;
                        }
                        case ParameterType::Int: {
                            int value = static_cast<int>(parameter.Value[0]);
                            if (ImGui::DragInt("値", &value))
                            {
                                parameter.Value[0] = static_cast<float>(value);
                                changed = true;
                            }
                            break;
                        }
                        case ParameterType::Color:
                            changed |= ImGui::ColorEdit4("値", parameter.Value.data());
                            break;
                        default: {
                            const int count =
                                static_cast<int>(parameter.Type) - static_cast<int>(ParameterType::Float) + 1;
                            changed |=
                                ImGui::DragScalarN("値", ImGuiDataType_Float, parameter.Value.data(), count, 0.01f);
                            break;
                        }
                    }
                    if (ImGui::SmallButton("削除"))
                    {
                        remove = static_cast<int>(index);
                    }
                    ImGui::TreePop();
                }
                ImGui::PopID();
            }
        }
        if (remove >= 0)
        {
            document.Data.Parameters.erase(document.Data.Parameters.begin() + remove);
            changed = true;
        }
        return changed;
    }

    void DrawPreview()
    {
        if (PanelTitle("プレビュー", "‹##HideLeftPanels", "左のパネルをたたむ"))
        {
            document.ShowLeft = false;
        }
        if (ImGui::Button("全体を表示"))
        {
            float radius = 1.0f;
            for (const auto& particle : document.Preview.Particles())
            {
                const auto& p = particle.Position;
                radius = (std::max)(radius, std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z));
            }
            document.Distance = (std::clamp)(radius * 2.5f, 0.25f, 2000.0f);
        }
        ImGui::SameLine();
        ImGui::Checkbox("グリッド", &document.ShowGrid);
        ImGui::SameLine();
        ImGui::ColorEdit3("背景", &document.Background.x, ImGuiColorEditFlags_NoInputs);
        const float width = (std::max)(64.0f, ImGui::GetContentRegionAvail().x);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 size(
            width, (std::max)(100.0f, ImGui::GetContentRegionAvail().y - ImGui::GetTextLineHeightWithSpacing() * 4));
        NiagaraRenderer::SetPreview(document.Applied, document.Preview.Particles(), document.Yaw, document.Pitch,
                                    document.Distance, document.Target, document.ShowGrid, document.Background);
        const auto texture = NiagaraRenderer::PreviewTexture();
        // ImageだけではActiveIdが設定されず、親ウィンドウの移動に入力が渡る。
        ImGui::InvisibleButton("NiagaraPreview", size,
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        const bool hovered = ImGui::IsItemHovered();
        const bool active = ImGui::IsItemActive();
        auto* draw = ImGui::GetWindowDrawList();
        const ImVec2 end(origin.x + size.x, origin.y + size.y);
        if (texture)
        {
            draw->AddImage(texture, origin, end);
        }
        else
        {
            draw->AddRectFilled(origin, end, IM_COL32(22, 23, 27, 255));
        }
        if (hovered)
        {
            document.Distance =
                (std::clamp)(document.Distance * std::pow(0.88f, ImGui::GetIO().MouseWheel), 0.25f, 2000.0f);
        }
        if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
        {
            document.Yaw += ImGui::GetIO().MouseDelta.x * 0.01f;
            document.Pitch = (std::clamp)(document.Pitch + ImGui::GetIO().MouseDelta.y * 0.01f, -1.5f, 1.5f);
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeAll);
        }
        if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Middle))
        {
            const float amount = document.Distance * 0.0015f;
            const auto delta = ImGui::GetIO().MouseDelta;
            document.Target.x -= std::cos(document.Yaw) * delta.x * amount;
            document.Target.z += std::sin(document.Yaw) * delta.x * amount;
            document.Target.y += delta.y * amount;
        }
        ImGui::Text("粒子 %zu / 上限で破棄 %llu", document.Preview.Particles().size(), document.Preview.Dropped());
        ImGui::TextDisabled("左ドラッグ: 回転 / 中ドラッグ: パン / ホイール: ズーム");
        if (!NiagaraRenderer::LastError().empty())
        {
            ImGui::TextWrapped("%s", NiagaraRenderer::LastError().c_str());
        }
    }

    const char* StageName(Stage stage)
    {
        switch (stage)
        {
            case Stage::SystemSpawn:
                return "System Spawn";
            case Stage::SystemUpdate:
                return "System Update";
            case Stage::EmitterSpawn:
                return "Emitter Spawn";
            case Stage::EmitterUpdate:
                return "Emitter Update";
            case Stage::ParticleSpawn:
                return "Particle Spawn";
            case Stage::ParticleUpdate:
                return "Particle Update";
        }
        return "Unknown";
    }

    Stage ModuleStage(const Module& module)
    {
        if (module.Kind == ModuleKind::CustomGraph)
        {
            return module.ExecutionStage;
        }
        if (module.Kind == ModuleKind::SpawnRate || module.Kind == ModuleKind::Burst ||
            module.Kind == ModuleKind::SpawnPerUnit || module.Kind == ModuleKind::BeatBurst ||
            module.Kind == ModuleKind::VFXDistanceBudget || module.Kind == ModuleKind::MatterSpawnRate)
        {
            return Stage::EmitterUpdate;
        }
        if (module.Kind == ModuleKind::Initialize || module.Kind == ModuleKind::Velocity ||
            module.Kind == ModuleKind::ConeVelocity || module.Kind == ModuleKind::BoxLocation ||
            module.Kind == ModuleKind::StaticMeshLocation || module.Kind == ModuleKind::SkeletalMeshLocation ||
            module.Kind == ModuleKind::ShapeLocation || module.Kind == ModuleKind::SpriteRotation)
        {
            return Stage::ParticleSpawn;
        }
        return Stage::ParticleUpdate;
    }

    ImU32 StageColor(Stage stage)
    {
        switch (stage)
        {
            case Stage::SystemSpawn:
            case Stage::SystemUpdate:
                return IM_COL32(54, 124, 146, 255);
            case Stage::EmitterSpawn:
            case Stage::EmitterUpdate:
                return IM_COL32(158, 94, 48, 255);
            case Stage::ParticleSpawn:
                return IM_COL32(94, 136, 60, 255);
            case Stage::ParticleUpdate:
                return IM_COL32(64, 112, 76, 255);
        }
        return IM_COL32(70, 70, 70, 255);
    }

    const char* ModuleDescription(ModuleKind kind)
    {
        switch (kind)
        {
            case ModuleKind::SpawnRate: return "毎秒一定の数の粒子を発生させます";
            case ModuleKind::Burst: return "決めた時刻にまとめて発生させます";
            case ModuleKind::Initialize: return "寿命・大きさ・色・発生半径の初期値";
            case ModuleKind::Velocity: return "初速とランダム幅";
            case ModuleKind::Gravity: return "一定の加速度をかけます";
            case ModuleKind::Drag: return "空気抵抗で減速させます";
            case ModuleKind::ColorOverLife: return "寿命に沿って色を変えます（カーブ可）";
            case ModuleKind::ScaleOverLife: return "寿命に沿って大きさを変えます（カーブ可）";
            case ModuleKind::Noise: return "軸ごとの揺らぎを加えます";
            case ModuleKind::GroundCollision: return "水平な地面で跳ね返します";
            case ModuleKind::DeathEventSpawn: return "消えたとき、別のエミッターから発生させます";
            case ModuleKind::CustomGraph: return "ノードで自由に計算して、粒子の属性へ書き込みます";
            case ModuleKind::ConeVelocity: return "円錐の範囲へ初速を加えます";
            case ModuleKind::PointAttraction: return "1 点へ引き寄せます（負の値で反発）";
            case ModuleKind::VortexForce: return "軸のまわりに渦を作ります";
            case ModuleKind::LimitVelocity: return "速度の上限を決めます";
            case ModuleKind::RenderRadialWave: return "中心から広がる波で押し引きします";
            case ModuleKind::RenderSpeedColor: return "速度に応じて色を変えます";
            case ModuleKind::CurlNoiseForce: return "煙のように渦巻く、発散しない揺らぎ";
            case ModuleKind::BoxLocation: return "箱の中から発生させます";
            case ModuleKind::SpawnPerUnit: return "移動した距離に応じて発生させます（軌跡向け）";
            case ModuleKind::BeatBurst: return "拍の強さで発生させます";
            case ModuleKind::PulseScale: return "大きさを周期的に変えます";
            case ModuleKind::VFXDistanceBudget: return "カメラから遠いほど発生数を減らします";
            case ModuleKind::SurfaceSlide: return "平面に沿って滑らせます";
            case ModuleKind::SplineFlow: return "始点から終点へ弧を描いて動かします";
            case ModuleKind::StaticMeshLocation: return "静的モデルの表面から発生させます";
            case ModuleKind::SkeletalMeshLocation: return "ボーンの位置から発生させます";
            case ModuleKind::ImpactSplitBurst: return "衝突したとき、火花と破片を発生させます";
            case ModuleKind::SceneDepthCollision: return "画面の深度を使って、シーンと衝突させます";
            case ModuleKind::MatterSpawnRate: return "物質シミュレーションの状態で発生数を変えます";
            case ModuleKind::ShapeLocation: return "球・円柱・円錐・トーラス・円盤から発生させます";
            case ModuleKind::SpriteRotation: return "スプライトの初期の角度と回転速度";
            case ModuleKind::WindForce: return "風の速度へ近づけます。突風も付けられます";
            case ModuleKind::KillVolume: return "範囲に入った（出た）粒子を消します";
            case ModuleKind::VelocityStretch: return "スプライトを進む向きへ速度に応じて伸ばします（火花・雨）";
            default: return "";
        }
    }

    // 段階ごとに分けた一覧。検索は英語名と説明のどちらでもできる
    bool ModulePalette(bool systemOnly, ModuleKind& chosen)
    {
        static char search[64]{};
        if (ImGui::IsWindowAppearing())
        {
            search[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(360.0f);
        const bool enter = ImGui::InputTextWithHint("##ModuleSearch", "モジュールを検索", search, sizeof(search),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        const ImGuiTextFilter filter(search);
        bool any = false;
        ImGui::BeginChild("ModuleChoices", {520.0f, 420.0f});
        for (const auto stage : {Stage::EmitterUpdate, Stage::ParticleSpawn, Stage::ParticleUpdate})
        {
            bool heading = false;
            for (int kind = 0; kind < static_cast<int>(ModuleKind::Count); ++kind)
            {
                const auto candidate = static_cast<ModuleKind>(kind);
                Module probe;
                probe.Kind = candidate;
                if ((systemOnly && candidate != ModuleKind::CustomGraph) || ModuleStage(probe) != stage ||
                    !(filter.PassFilter(ModuleName(candidate)) || filter.PassFilter(ModuleDescription(candidate))))
                {
                    continue;
                }
                if (!heading)
                {
                    ImGui::SeparatorText(StageName(stage));
                    heading = true;
                }
                ImGui::PushID(kind);
                const bool picked = ImGui::Selectable("##Module", false, ImGuiSelectableFlags_AllowOverlap);
                ImGui::SameLine();
                ImGui::TextUnformatted(ModuleName(candidate));
                ImGui::SameLine(190.0f);
                ImGui::TextDisabled("%s", ModuleDescription(candidate));
                ImGui::PopID();
                if (picked || (enter && !any))
                {
                    chosen = candidate;
                    ImGui::EndChild();
                    ImGui::CloseCurrentPopup();
                    return true;
                }
                any = true;
            }
        }
        if (!any)
        {
            ImGui::TextDisabled("見つかりません");
        }
        ImGui::EndChild();
        return false;
    }

    // ドラッグ＆ドロップで並べ替える。ドロップした行の位置へ移す（同じ一覧の中だけ）
    constexpr const char* kModulePayload = "NIAGARA_MODULE";

    struct ModuleDrag
    {
        uint64_t Module = 0;
        uint64_t Target = 0;
    };

    // insideCanvas：ノードエディターのキャンバス内では座標が変換されているので、ドラッグ中の小窓を出さない
    void ModuleDragSource(const Module& module, bool insideCanvas)
    {
        const ImGuiDragDropFlags flags =
            ImGuiDragDropFlags_SourceAllowNullID | (insideCanvas ? ImGuiDragDropFlags_SourceNoPreviewTooltip : 0);
        if (ImGui::BeginDragDropSource(flags))
        {
            ImGui::SetDragDropPayload(kModulePayload, &module.Id, sizeof(module.Id));
            ImGui::TextUnformatted(ModuleName(module.Kind));
            ImGui::EndDragDropSource();
        }
    }

    void ModuleDropTarget(const Module& module, ModuleDrag& drag)
    {
        if (!ImGui::BeginDragDropTarget())
        {
            return;
        }
        if (const auto* payload = ImGui::AcceptDragDropPayload(kModulePayload))
        {
            drag.Module = *static_cast<const uint64_t*>(payload->Data);
            drag.Target = module.Id;
        }
        ImGui::EndDragDropTarget();
    }

    bool ApplyModuleDrag(std::vector<Module>& modules, const ModuleDrag& drag)
    {
        if (drag.Module == 0 || drag.Module == drag.Target)
        {
            return false;
        }
        const auto findIndex = [&](uint64_t id) {
            return std::find_if(modules.begin(), modules.end(), [&](const auto& item) { return item.Id == id; }) -
                   modules.begin();
        };
        const auto from = findIndex(drag.Module);
        const auto to = findIndex(drag.Target);
        if (from >= static_cast<std::ptrdiff_t>(modules.size()) || to >= static_cast<std::ptrdiff_t>(modules.size()))
        {
            return false; // 別の一覧（別のエミッター）からのドロップは受け付けない
        }
        Module moved = std::move(modules[from]);
        modules.erase(modules.begin() + from);
        modules.insert(modules.begin() + to, std::move(moved));
        return true;
    }

    // 選択パネルのモジュール一覧（行をドラッグして並べ替え）
    bool DrawModuleList(std::vector<Module>& modules)
    {
        ModuleDrag drag;
        for (const auto& module : modules)
        {
            ImGui::PushID(static_cast<int>(module.Id));
            if (ImGui::Selectable(ModuleName(module.Kind), document.SelectedModule == module.Id))
            {
                document.SelectedModule = module.Id;
            }
            ImGui::SetItemTooltip("ドラッグで並べ替え");
            ModuleDragSource(module, false);
            ModuleDropTarget(module, drag);
            ImGui::PopID();
        }
        return ApplyModuleDrag(modules, drag);
    }

    constexpr float kCardWidth = 236.0f;

    // カードの中の、実行段階（Spawn / Update）ごとの帯とモジュールの行
    bool DrawOverviewStack(std::vector<Module>& modules, uint64_t emitterId)
    {
        bool changed = false;
        ModuleDrag drag;
        std::optional<Stage> previous;
        auto* draw = ImGui::GetWindowDrawList();
        const float rowHeight = ImGui::GetFrameHeight();
        for (auto& module : modules)
        {
            const auto stage = ModuleStage(module);
            if (previous != stage)
            {
                // 段階の帯：カード幅いっぱいに、段階の色を薄く敷く
                ImGui::Dummy({0, 2});
                const auto min = ImGui::GetCursorScreenPos();
                const float bandHeight = ImGui::GetTextLineHeightWithSpacing();
                draw->AddRectFilled(min, {min.x + kCardWidth, min.y + bandHeight},
                                    GraphVisuals::ShadeColor(StageColor(stage), 0.55f, 0.55f), 3.0f);
                draw->AddRectFilled(min, {min.x + 3, min.y + bandHeight}, StageColor(stage), 1.0f);
                ImGui::SetCursorScreenPos({min.x + 9, min.y + 1});
                ImGui::TextUnformatted(StageName(stage));
                ImGui::SetCursorScreenPos({min.x, min.y + bandHeight + 2});
                previous = stage;
            }
            ImGui::PushID(static_cast<int>(module.Id));
            const auto rowMin = ImGui::GetCursorScreenPos();
            // 行の左に段階の色の細い印、右端に有効 / 無効
            draw->AddRectFilled({rowMin.x + 4, rowMin.y + 4}, {rowMin.x + 6, rowMin.y + rowHeight - 4},
                                module.Enabled ? StageColor(stage) : IM_COL32(80, 80, 80, 255));
            ImGui::SetCursorScreenPos({rowMin.x + 12, rowMin.y});
            if (!module.Enabled)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            }
            if (ImGui::Selectable(ModuleName(module.Kind), document.SelectedModule == module.Id, 0,
                                  {kCardWidth - 12 - rowHeight - 4, rowHeight}))
            {
                document.SelectedEmitter = emitterId;
                document.SelectedModule = module.Id;
            }
            if (!module.Enabled)
            {
                ImGui::PopStyleColor();
            }
            ModuleDragSource(module, true);
            ModuleDropTarget(module, drag);
            ImGui::SameLine(0, 4);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {3, 3});
            changed |= ImGui::Checkbox("##Enabled", &module.Enabled);
            ImGui::PopStyleVar();
            ImGui::SetItemTooltip("モジュールの有効 / 無効");
            ImGui::PopID();
        }
        changed |= ApplyModuleDrag(modules, drag);
        return changed;
    }

    // エミッターカードの見出しに置く、小さなトグル（有効 / ソロ）
    bool CardToggle(const char* label, bool& value, const char* tooltip)
    {
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, {6, 1});
        ImGui::PushStyleColor(ImGuiCol_Button, value ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive) : ImVec4(0, 0, 0, 0.25f));
        const bool pressed = ImGui::SmallButton(label);
        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("%s", tooltip);
        if (pressed)
        {
            value = !value;
        }
        return pressed;
    }

    const char* RendererName(RendererKind kind)
    {
        switch (kind)
        {
            case RendererKind::Sprite:
                return "Sprite";
            case RendererKind::Mesh:
                return "Mesh";
            case RendererKind::Ribbon:
                return "Ribbon";
        }
        return "Unknown";
    }

    // キャンバス右上の操作ボタンと右下のミニマップ（Nodes::End() の直後に呼ぶ）
    void DrawCanvasControls(ImVec2 canvasMin, ImVec2 canvasMax, const std::function<ImU32(uint64_t)>& nodeColor)
    {
        switch (GraphUI::CanvasOverlay(canvasMin, canvasMax, document.ShowMinimap, document.Maximized))
        {
            case GraphUI::OverlayAction::Frame:
                Nodes::NavigateToContent();
                break;
            case GraphUI::OverlayAction::ToggleMinimap:
                document.ShowMinimap = !document.ShowMinimap;
                break;
            case GraphUI::OverlayAction::ToggleMaximize:
                document.Maximized = !document.Maximized;
                break;
            case GraphUI::OverlayAction::None:
                break;
        }
        if (document.ShowMinimap)
        {
            GraphUI::Minimap(canvasMin, canvasMax, nodeColor);
        }
    }

    // ---- エミッターの追加 / 複製 / 削除（詳細パネルのボタンと概要の右クリックで共通）
    void AddEmitter()
    {
        auto prototype = MakeDefaultSystem().Emitters.front();
        prototype.Id = NextId(document.Data);
        uint64_t identity = prototype.Id + 1;
        for (auto& module : prototype.Modules)
        {
            module.Id = identity++;
        }
        prototype.Name = "Emitter " + std::to_string(document.Data.Emitters.size() + 1);
        prototype.Position = {280.0f + document.Data.Emitters.size() * 270.0f, 30.0f};
        document.SelectedEmitter = prototype.Id;
        document.SelectedModule = 0;
        document.Data.Emitters.push_back(std::move(prototype));
        document.RestoreOverview = true;
    }

    void DuplicateEmitter(const Emitter& source)
    {
        auto copy = source;
        copy.Id = NextId(document.Data);
        uint64_t id = copy.Id + 1;
        for (auto& module : copy.Modules)
        {
            module.Id = id++;
        }
        copy.Name += " Copy";
        copy.Position[0] += 270.0f;
        document.RestoreOverview = true;
        document.SelectedEmitter = copy.Id;
        document.SelectedModule = 0;
        document.Data.Emitters.push_back(std::move(copy));
    }

    void DeleteEmitter(uint64_t emitterId)
    {
        const auto found = std::find_if(document.Data.Emitters.begin(), document.Data.Emitters.end(),
                                        [&](const auto& item) { return item.Id == emitterId; });
        if (found == document.Data.Emitters.end())
        {
            return;
        }
        // イベントの送り先はエミッター番号。片方でも失われたら、誤発生を防ぐためモジュールを無効にする。
        const auto removed = static_cast<float>(found - document.Data.Emitters.begin());
        for (auto& other : document.Data.Emitters)
        {
            for (auto& module : other.Modules)
            {
                if (module.Kind != ModuleKind::DeathEventSpawn && module.Kind != ModuleKind::ImpactSplitBurst)
                {
                    continue;
                }
                const size_t targetCount = module.Kind == ModuleKind::ImpactSplitBurst ? 2 : 1;
                for (size_t i = 0; i < targetCount; ++i)
                {
                    auto& target = module.Secondary[i];
                    if (target == removed)
                    {
                        module.Enabled = false;
                        target = 0;
                    }
                    else if (target > removed)
                    {
                        target -= 1.0f;
                    }
                }
            }
        }
        std::erase_if(document.Data.Emitters, [&](const auto& item) { return item.Id == emitterId; });
        SelectFirst();
    }

    // 概要のノードの右クリック（UE の Niagara システムと同じく、エミッターの有効 / ソロ / 複製 / 削除）
    bool DrawEmitterMenu(uint64_t nodeId)
    {
        using VectorIcons::Icon;
        const auto found = std::find_if(document.Data.Emitters.begin(), document.Data.Emitters.end(),
                                        [&](const auto& item) { return item.Id == nodeId; });
        if (found == document.Data.Emitters.end())
        {
            // システムのノード
            ImGui::TextDisabled("%s", document.Data.Name.c_str());
            EditorMenus::Section("システム");
            if (EditorMenus::Item(Icon::Add, "エミッターを追加"))
            {
                AddEmitter();
                return true;
            }
            return false;
        }
        Emitter& emitter = *found;
        bool changed = false;
        ImGui::TextDisabled("%s", emitter.Name.c_str());
        EditorMenus::Section("エミッター");
        if (EditorMenus::Item(Icon::Check, "有効", nullptr, true, 0, emitter.Enabled))
        {
            emitter.Enabled = !emitter.Enabled;
            changed = true;
        }
        if (EditorMenus::Item(Icon::Play, "ソロ", nullptr, true, 0, emitter.Solo))
        {
            emitter.Solo = !emitter.Solo;
            changed = true;
        }
        EditorMenus::Section("編集");
        if (EditorMenus::Item(Icon::Duplicate, "複製"))
        {
            DuplicateEmitter(emitter); // 配列が伸びて emitter の参照が無効になるので、すぐ戻る
            return true;
        }
        if (EditorMenus::Item(Icon::Delete, "削除"))
        {
            DeleteEmitter(emitter.Id);
            return true;
        }
        return changed;
    }

    bool DrawOverview()
    {
        bool changed = false;
        if (ImGui::Button("エミッターを追加"))
        {
            AddEmitter();
            changed = true;
        }
        if (!document.OverviewContext)
        {
            Nodes::Config config;
            config.SettingsFile = nullptr;
            document.OverviewContext = Nodes::CreateEditor(&config);
            document.RestoreOverview = true;
        }
        Nodes::SetCurrentEditor(document.OverviewContext);
        const Nodes::NodeId systemNode(static_cast<uintptr_t>(~uint64_t(0)));
        const bool fitOverview = document.RestoreOverview;
        if (document.RestoreOverview)
        {
            Nodes::SetNodePosition(systemNode, {0, 30});
            for (const auto& emitter : document.Data.Emitters)
            {
                Nodes::SetNodePosition(Nodes::NodeId(emitter.Id), {emitter.Position[0], emitter.Position[1]});
            }
            document.RestoreOverview = false;
        }
        GraphVisuals::PushCanvasStyle();
        const ImVec2 canvasMin = ImGui::GetCursorScreenPos();
        const float canvasHeight = (std::max)(120.0f, ImGui::GetContentRegionAvail().y);
        const ImVec2 canvasMax(canvasMin.x + ImGui::GetContentRegionAvail().x, canvasMin.y + canvasHeight);
        Nodes::Begin("NiagaraSystemCanvas", {0, canvasHeight});
        GraphUI::SetCanvasFontDensity(GraphUI::CanvasFontDensity()); // 拡大しても文字をくっきり
        Nodes::BeginNode(systemNode);
        if (ImGui::Selectable(document.Data.Name.c_str(), document.SelectedEmitter == 0, 0, {kCardWidth, 26}))
        {
            document.SelectedEmitter = document.SelectedModule = 0;
        }
        const float systemHeader = ImGui::GetItemRectMax().y;
        ImGui::TextDisabled("System / %zu Emitters", document.Data.Emitters.size());
        changed |= DrawOverviewStack(document.Data.Modules, 0);
        Nodes::EndNode();
        GraphVisuals::DrawHeader(systemNode, systemHeader, StageColor(Stage::SystemUpdate));
        for (auto& emitter : document.Data.Emitters)
        {
            ImGui::PushID(static_cast<int>(emitter.Id));
            Nodes::BeginNode(Nodes::NodeId(emitter.Id));
            if (ImGui::Selectable(emitter.Name.c_str(), document.SelectedEmitter == emitter.Id, 0, {kCardWidth, 26}))
            {
                document.SelectedEmitter = emitter.Id;
                document.SelectedModule = 0;
            }
            const float emitterHeader = ImGui::GetItemRectMax().y;
            changed |= CardToggle("有効", emitter.Enabled, "エミッターの有効 / 無効");
            ImGui::SameLine();
            changed |= CardToggle("ソロ", emitter.Solo, "このエミッターだけを再生します");
            ImGui::SameLine();
            ImGui::TextDisabled("%u 粒子", emitter.MaxParticles);
            changed |= DrawOverviewStack(emitter.Modules, emitter.Id);
            // Render の段：描画の種類とマテリアル
            {
                ImGui::Dummy({0, 2});
                const auto min = ImGui::GetCursorScreenPos();
                const float bandHeight = ImGui::GetTextLineHeightWithSpacing();
                auto* draw = ImGui::GetWindowDrawList();
                const ImU32 renderColor = IM_COL32(150, 70, 110, 255);
                draw->AddRectFilled(min, {min.x + kCardWidth, min.y + bandHeight},
                                    GraphVisuals::ShadeColor(renderColor, 0.55f, 0.55f), 3.0f);
                draw->AddRectFilled(min, {min.x + 3, min.y + bandHeight}, renderColor, 1.0f);
                ImGui::SetCursorScreenPos({min.x + 9, min.y + 1});
                ImGui::Text("Render · %s%s", RendererName(emitter.Renderer), emitter.Material ? " · マテリアルあり" : "");
                ImGui::SetCursorScreenPos({min.x, min.y + bandHeight + 4});
                ImGui::Dummy({kCardWidth, 0});
            }
            Nodes::EndNode();
            GraphVisuals::DrawHeader(Nodes::NodeId(emitter.Id), emitterHeader, StageColor(Stage::EmitterUpdate));
            const auto position = Nodes::GetNodePosition(Nodes::NodeId(emitter.Id));
            if (position.x != emitter.Position[0] || position.y != emitter.Position[1])
            {
                emitter.Position = {position.x, position.y};
                changed = true;
            }
            ImGui::PopID();
        }
        if (fitOverview)
        {
            Nodes::NavigateToContent(0.0f);
        }
        // 右クリックメニュー（ポップアップは画面座標で開く）
        static Nodes::NodeId contextNode;
        const bool nodeMenu = Nodes::ShowNodeContextMenu(&contextNode);
        const bool backgroundMenu = Nodes::ShowBackgroundContextMenu();
        Nodes::Suspend();
        GraphUI::SetCanvasFontDensity(1.0f);
        if (nodeMenu)
        {
            if (contextNode.Get() != systemNode.Get())
            {
                document.SelectedEmitter = contextNode.Get();
                document.SelectedModule = 0;
            }
            ImGui::OpenPopup("NiagaraEmitterMenu");
        }
        if (backgroundMenu)
        {
            ImGui::OpenPopup("NiagaraOverviewMenu");
        }
        if (ImGui::BeginPopup("NiagaraEmitterMenu"))
        {
            changed |= DrawEmitterMenu(contextNode.Get());
            ImGui::EndPopup();
        }
        if (ImGui::BeginPopup("NiagaraOverviewMenu"))
        {
            EditorMenus::Section("エミッター");
            if (EditorMenus::Item(VectorIcons::Icon::Add, "エミッターを追加"))
            {
                AddEmitter();
                changed = true;
            }
            ImGui::EndPopup();
        }
        Nodes::Resume();
        GraphUI::SetCanvasFontDensity(GraphUI::CanvasFontDensity());
        Nodes::End();
        GraphUI::SetCanvasFontDensity(1.0f);
        // キャンバスの上に重ねる操作ボタンとミニマップ（ノードより前に出すため End の後に描く）
        DrawCanvasControls(canvasMin, canvasMax, [](uint64_t id) {
            return id == ~uint64_t(0) ? StageColor(Stage::SystemUpdate) : StageColor(Stage::EmitterUpdate);
        });
        Nodes::PopStyleColor(6);
        Nodes::SetCurrentEditor(nullptr);
        return changed;
    }

    bool DrawCurve(Module& module)
    {
        bool changed = false;
        if (ImGui::TreeNode("寿命カーブ（0～1）"))
        {
            if (ImGui::Button("キーを追加"))
            {
                module.Curve.push_back({1.0f, module.Secondary});
                changed = true;
            }
            int remove = -1;
            for (size_t index = 0; index < module.Curve.size(); ++index)
            {
                auto& key = module.Curve[index];
                ImGui::PushID(static_cast<int>(index));
                changed |= ImGui::DragFloat("時刻", &key.Time, 0.01f, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat4("値", key.Value.data(), 0.01f);
                if (ImGui::SmallButton("削除"))
                {
                    remove = static_cast<int>(index);
                }
                ImGui::PopID();
            }
            if (remove >= 0)
            {
                module.Curve.erase(module.Curve.begin() + remove);
                changed = true;
            }
            if (changed)
            {
                std::stable_sort(module.Curve.begin(), module.Curve.end(), [](const auto& a, const auto& b) {
                    return a.Time < b.Time;
                });
            }
            ImGui::TreePop();
        }
        return changed;
    }

    bool DrawModuleValues(Module& module)
    {
        bool changed = ImGui::Checkbox("モジュール有効", &module.Enabled);
        const char* binding = module.ParameterName.empty() ? "直接指定" : module.ParameterName.c_str();
        if (ImGui::BeginCombo("入力の参照", binding))
        {
            if (ImGui::Selectable("直接指定", module.ParameterName.empty()))
            {
                module.ParameterName.clear();
                changed = true;
            }
            for (const auto& parameter : document.Data.Parameters)
            {
                if (ImGui::Selectable(parameter.Name.c_str(), parameter.Name == module.ParameterName))
                {
                    module.ParameterName = parameter.Name;
                    changed = true;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::BeginDisabled(!module.ParameterName.empty());
        switch (module.Kind)
        {
            case ModuleKind::ConeVelocity:
                changed |= ImGui::DragFloat3("軸", module.Value.data(), 0.01f);
                changed |= ImGui::DragFloat("速度 (m/s)", &module.Value[3], 0.05f, 0, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("開き角 (度)", &module.Secondary[0], 0.1f, 0, 180, "%.1f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("速度のランダム幅", &module.Secondary[1], 0.05f, 0, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::ShapeLocation: {
                int shape = static_cast<int>(module.Secondary[0]);
                if (ImGui::Combo("形", &shape, "球\0半球\0円柱\0円錐\0トーラス\0円盤\0"))
                {
                    module.Secondary[0] = static_cast<float>(shape);
                    changed = true;
                }
                const auto selected = static_cast<SpawnShape>(shape);
                changed |= ImGui::DragFloat("半径 (m)", &module.Value[0], 0.01f, 0, 10000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                if (selected != SpawnShape::Sphere && selected != SpawnShape::Hemisphere)
                {
                    changed |= ImGui::DragFloat(selected == SpawnShape::Torus  ? "管の半径 (m)"
                                                : selected == SpawnShape::Disc ? "帯の幅 (m)"
                                                                               : "高さ (m)",
                                                &module.Value[1], 0.01f, 0, 10000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                }
                changed |= ImGui::DragFloat("角度の範囲 (度)", &module.Value[2], 1.0f, 0, 360, "%.0f", ImGuiSliderFlags_AlwaysClamp);
                break;
            }
            case ModuleKind::SpriteRotation:
                changed |= ImGui::DragFloatRange2("初期の角度 (度)", &module.Value[0], &module.Value[1], 1.0f, -3600, 3600, "%.0f");
                changed |= ImGui::DragFloatRange2("回転速度 (度/秒)", &module.Value[2], &module.Value[3], 1.0f, -36000, 36000, "%.0f");
                ImGui::TextWrapped("範囲の中からランダムに選びます。スプライトだけに効き、Velocity Stretch で伸びている間は進む向きを優先します。");
                break;
            case ModuleKind::WindForce:
                changed |= ImGui::DragFloat3("風の速度 (m/s)", module.Value.data(), 0.05f);
                changed |= ImGui::DragFloat("追従の速さ (1/秒)", &module.Value[3], 0.01f, 0, 1000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::KillVolume:
                changed |= ImGui::DragFloat3("中心", module.Value.data(), 0.05f);
                break;
            case ModuleKind::VelocityStretch:
                changed |= ImGui::DragFloat("1 m/s あたりの伸び", &module.Value[0], 0.005f, 0, 100, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最大の長さ (倍)", &module.Value[1], 0.05f, 1, 1000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("伸び始める速度 (m/s)", &module.Value[2], 0.05f, 0, 10000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::PointAttraction:
                changed |= ImGui::DragFloat3("中心", module.Value.data(), 0.05f);
                changed |= ImGui::DragFloat("吸引加速度 (m/s²)", &module.Value[3], 0.05f);
                changed |= ImGui::DragFloat("半径 (m)", &module.Secondary[0], 0.05f, 0.01f, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("減衰指数", &module.Secondary[1], 0.01f, 0, 16, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::VortexForce:
                changed |= ImGui::DragFloat3("渦の軸", module.Value.data(), 0.01f);
                changed |= ImGui::DragFloat("接線加速度 (m/s²)", &module.Value[3], 0.05f);
                changed |= ImGui::DragFloat3("渦の中心", module.Secondary.data(), 0.05f);
                changed |= ImGui::DragFloat("半径 (m)", &module.Secondary[3], 0.05f, 0.01f, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::LimitVelocity:
                changed |= ImGui::DragFloat("最大速度 (m/s)", &module.Value[0], 0.05f, 0, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                ImGui::TextWrapped("このモジュールより前の力を含めて速度を制限します。");
                break;
            case ModuleKind::RenderRadialWave:
                changed |= ImGui::DragFloat3("波の中心", module.Value.data(), 0.05f);
                changed |= ImGui::DragFloat("振幅 (m/s²)", &module.Value[3], 0.05f);
                changed |= ImGui::DragFloat("位相速度 (周期/秒)", &module.Secondary[0], 0.05f);
                changed |= ImGui::DragFloat("周波数 (周期/m)", &module.Secondary[1], 0.01f, 0, 100, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("位相 (rad)", &module.Secondary[2], 0.01f);
                changed |= ImGui::DragFloat("影響半径 (m)", &module.Secondary[3], 0.05f, 0.01f, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::RenderSpeedColor:
                changed |= ImGui::ColorEdit3("低速カラー", module.Value.data(),
                                             ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                changed |= ImGui::ColorEdit3("高速カラー", module.Secondary.data(),
                                             ImGuiColorEditFlags_HDR | ImGuiColorEditFlags_Float);
                changed |= ImGui::DragFloat("最低速度 (m/s)", &module.Value[3], 0.05f, 0, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最高速度 (m/s)", &module.Secondary[3], 0.05f, 0, 10000, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                ImGui::TextWrapped("初期カラーのRGBへ乗算します。アルファは変更しません。");
                break;
            case ModuleKind::MatterSpawnRate:
                changed |= ImGui::DragFloat("最大発生数 / 秒", &module.Value[0], 1.0f, 0.0f, 1000000.0f, "%.1f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::SpawnRate:
                changed |= ImGui::DragFloat("発生数 / 秒", &module.Value[0], 1.0f, 0.0f, 100000.0f, "%.1f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::Burst:
                changed |= ImGui::DragFloat("発生数", &module.Value[0], 1.0f, 0.0f, 100000.0f, "%.0f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("発生時刻 (秒)", &module.Value[1], 0.01f, 0.0f, document.Data.Duration,
                                            "%.3f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::Initialize:
                changed |= ImGui::ColorEdit4("初期カラー", module.Value.data());
                changed |= ImGui::DragFloat("寿命 (秒)", &module.Secondary[0], 0.01f, 0.01f, 3600.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("サイズ (m)", &module.Secondary[1], 0.01f, 0.001f, 1000.0f, "%.3f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("発生半径 (m)", &module.Secondary[2], 0.01f, 0.0f, 1000.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::Velocity:
            case ModuleKind::Gravity:
                changed |= ImGui::DragFloat3(module.Kind == ModuleKind::Velocity ? "速度 (m/s)" : "加速度 (m/s²)",
                                             module.Value.data(), 0.05f);
                if (module.Kind == ModuleKind::Velocity)
                {
                    changed |= ImGui::DragFloat3("ランダム幅 (±)", module.Secondary.data(), 0.01f, 0.0f, 1000.0f,
                                                 "%.2f", ImGuiSliderFlags_AlwaysClamp);
                }
                break;
            case ModuleKind::ColorOverLife:
                changed |= ImGui::ColorEdit4("開始カラー", module.Value.data());
                changed |= ImGui::ColorEdit4("終了カラー", module.Secondary.data());
                changed |= DrawCurve(module);
                break;
            case ModuleKind::ScaleOverLife:
                changed |= ImGui::DragFloat("開始倍率", &module.Value[0], 0.01f);
                changed |= ImGui::DragFloat("終了倍率", &module.Secondary[0], 0.01f);
                changed |= DrawCurve(module);
                break;
            case ModuleKind::CustomGraph: {
                int attribute = static_cast<int>(module.Target);
                if (module.ExecutionStage <= Stage::ParticleUpdate &&
                    ImGui::Combo("書き込み属性", &attribute, "Position\0Velocity\0Color\0Size\0Lifetime\0Custom X\0Custom Y\0Rotation (度)\0"))
                {
                    module.Target = static_cast<Attribute>(attribute);
                    changed = true;
                }
                int stage = static_cast<int>(module.ExecutionStage);
                if (ImGui::Combo(
                        "実行段階", &stage,
                        "Particle Spawn\0Particle Update\0System Spawn\0System Update\0Emitter Spawn\0Emitter Update\0"))
                {
                    module.ExecutionStage = static_cast<Stage>(stage);
                    changed = true;
                }
                if (module.ExecutionStage >= Stage::SystemSpawn)
                {
                    if (ImGui::BeginCombo("書き込み先", module.WriteParameter.empty() ? "パラメーターを選択"
                                                                                      : module.WriteParameter.c_str()))
                    {
                        for (const auto& parameter : document.Data.Parameters)
                        {
                            const bool systemStage = module.ExecutionStage == Stage::SystemSpawn ||
                                                     module.ExecutionStage == Stage::SystemUpdate;
                            if (parameter.Scope != (systemStage ? ParameterScope::System : ParameterScope::Emitter))
                            {
                                continue;
                            }
                            if (ImGui::Selectable(parameter.Name.c_str(), parameter.Name == module.WriteParameter))
                            {
                                module.WriteParameter = parameter.Name;
                                changed = true;
                            }
                        }
                        ImGui::EndCombo();
                    }
                }
                ImGui::TextWrapped("中央のモジュールグラフで処理を編集し、出力に使うノードを選択します。");
                break;
            }
            case ModuleKind::Drag:
                changed |= ImGui::DragFloat("抵抗係数", &module.Value[0], 0.01f, 0.0f, 100.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::SceneDepthCollision:
                changed |= ImGui::SliderFloat("反発係数", &module.Value[0], 0.0f, 1.0f);
                changed |= ImGui::DragFloat("表面からの間隔", &module.Value[1], 0.005f, 0.0f, 10.0f,
                                            "%.3f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最大貫通補正距離", &module.Value[2], 0.01f, 0.0f, 100.0f,
                                            "%.3f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::ImpactSplitBurst: {
                const char* targetLabels[] = {"火花の発生先番号", "破片の発生先番号"};
                const char* countLabels[] = {"火花の数", "破片の数"};
                for (int i = 0; i < 2; ++i)
                {
                    int target = static_cast<int>(module.Secondary[i]);
                    int count = static_cast<int>(module.Value[i]);
                    if (ImGui::DragInt(targetLabels[i], &target, 1, 0, 255, "%d", ImGuiSliderFlags_AlwaysClamp))
                    {
                        module.Secondary[i] = static_cast<float>(target);
                        changed = true;
                    }
                    if (ImGui::DragInt(countLabels[i], &count, 1, 0, 10000, "%d", ImGuiSliderFlags_AlwaysClamp))
                    {
                        module.Value[i] = static_cast<float>(count);
                        changed = true;
                    }
                }
                changed |= ImGui::DragFloat("最低衝突速度", &module.Value[2], 0.01f, 0.01f, 1000.0f,
                                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("初速への加算倍率", &module.Value[3], 0.01f, 0, 10.0f,
                                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
                break;
            }
            case ModuleKind::StaticMeshLocation:
                changed |= ImGui::DragFloat("法線方向の初速", &module.Value[0], 0.01f);
                ImGui::TextWrapped("同じエンティティの静的モデルを発生元にします。速度を設定するモジュールの後に置くと、法線方向の速度が加算されます。");
                break;
            case ModuleKind::SkeletalMeshLocation: {
                int bone = static_cast<int>(module.Value[0]);
                if (ImGui::DragInt("ボーン番号 (-1 = ランダム)", &bone, 1, -1, 65535))
                {
                    module.Value[0] = static_cast<float>(bone);
                    changed = true;
                }
                ImGui::TextWrapped("同じエンティティのアニメーションモデルのボーンを発生元にします。");
                break;
            }
            case ModuleKind::SplineFlow:
                changed |= ImGui::DragFloat3("始点", module.Secondary.data(), 0.01f);
                changed |= ImGui::DragFloat3("終点", module.Value.data(), 0.01f);
                changed |= ImGui::DragFloat("弧の高さ", &module.Secondary[3], 0.01f);
                changed |= ImGui::DragFloat("移動時間 (秒)", &module.Value[3], 0.01f, 0.02f, 1000.0f,
                                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::SurfaceSlide:
                changed |= ImGui::DragFloat3("平面の法線", module.Value.data(), 0.01f);
                changed |= ImGui::DragFloat("原点からの距離", &module.Value[3], 0.01f);
                changed |= ImGui::DragFloat("摩擦", &module.Secondary[0], 0.01f, 0.0f, 100.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::VFXDistanceBudget:
                changed |= ImGui::DragFloat("間引きを始める距離", &module.Value[0], 0.1f, 0.0f, 100000.0f,
                                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最小密度に達する距離", &module.Value[1], 0.1f, 0.01f, 100000.0f,
                                            "%.2f", ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::SliderFloat("遠距離の発生倍率", &module.Value[2], 0.0f, 1.0f);
                break;
            case ModuleKind::BeatBurst:
                changed |= ImGui::DragFloat("拍の強度", &module.Value[0], 0.01f, 0.0f, 1.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最大発生数", &module.Secondary[0], 1.0f, 0.0f, 10000.0f, "%.0f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("発生しきい値", &module.Secondary[1], 0.01f, 0.01f, 1.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::PulseScale:
                changed |= ImGui::DragFloat("最小スケール", &module.Value[0], 0.01f, 0.0f, 100.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("最大スケール", &module.Value[1], 0.01f, 0.0f, 100.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("周波数 (Hz)", &module.Value[2], 0.01f, 0.0f, 100.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::SpawnPerUnit:
                changed |= ImGui::DragFloat("距離あたりの発生数", &module.Value[0], 0.1f, 0.0f, 10000.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("テレポート判定距離", &module.Secondary[0], 0.1f, 0.01f, 100000.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::BoxLocation:
                changed |= ImGui::DragFloat3("ボックスの半サイズ", module.Value.data(), 0.01f, 0.0f, 10000.0f,
                                             "%.2f", ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::CurlNoiseForce:
                changed |= ImGui::DragFloat("強度", &module.Value[0], 0.01f);
                changed |= ImGui::DragFloat("空間周波数", &module.Secondary[0], 0.01f, 0.001f, 1000.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                changed |= ImGui::DragFloat("変化速度", &module.Secondary[1], 0.01f);
                break;
            case ModuleKind::Noise:
                changed |= ImGui::DragFloat3("揺らぎの加速度", module.Value.data(), 0.01f);
                changed |= ImGui::DragFloat("周波数", &module.Secondary[0], 0.01f, 0.001f, 1000.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::GroundCollision:
                changed |= ImGui::DragFloat("地面の高さ", &module.Value[0], 0.01f);
                changed |= ImGui::DragFloat("反発係数", &module.Value[1], 0.01f, 0.0f, 1.0f, "%.2f",
                                            ImGuiSliderFlags_AlwaysClamp);
                break;
            case ModuleKind::DeathEventSpawn: {
                changed |= ImGui::DragFloat("死亡時の発生数", &module.Value[0], 1.0f, 0.0f, 10000.0f, "%.0f",
                                            ImGuiSliderFlags_AlwaysClamp);
                int target = static_cast<int>(module.Secondary[0]);
                const char* targetName = target >= 0 && target < static_cast<int>(document.Data.Emitters.size())
                                             ? document.Data.Emitters[target].Name.c_str()
                                             : "未設定";
                if (ImGui::BeginCombo("発生先エミッター", targetName))
                {
                    for (size_t index = 0; index < document.Data.Emitters.size(); ++index)
                    {
                        if (ImGui::Selectable(document.Data.Emitters[index].Name.c_str(),
                                              target == static_cast<int>(index)))
                        {
                            module.Secondary[0] = static_cast<float>(index);
                            changed = true;
                        }
                    }
                    ImGui::EndCombo();
                }
                break;
            }
            default:
                break;
        }
        ImGui::EndDisabled();
        // パラメーターで置き換わるのは Value だけなので、Secondary の設定はいつでも編集できる
        if (module.Kind == ModuleKind::ShapeLocation)
        {
            bool surface = module.Secondary[1] > 0.5f;
            if (ImGui::Checkbox("表面だけから発生", &surface))
            {
                module.Secondary[1] = surface ? 1.0f : 0.0f;
                changed = true;
            }
            changed |= ImGui::DragFloat("外向きの初速 (m/s)", &module.Secondary[2], 0.05f);
            ImGui::TextWrapped("発生位置へ加算します。外向きの初速は、速度を設定するモジュールより後に置くと残ります。");
        }
        else if (module.Kind == ModuleKind::WindForce)
        {
            changed |= ImGui::SliderFloat("突風の強さ", &module.Secondary[0], 0.0f, 2.0f);
            changed |= ImGui::DragFloat("突風の周波数 (Hz)", &module.Secondary[1], 0.01f, 0, 100, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        }
        else if (module.Kind == ModuleKind::KillVolume)
        {
            int mode = static_cast<int>(module.Secondary[3]);
            if (ImGui::Combo("消す範囲", &mode, "箱の中\0箱の外\0球の中\0球の外\0平面の裏側\0"))
            {
                // 平面の法線と大きさは同じ場所を使うので、切り替えたら使える値にする
                const bool plane = mode == static_cast<int>(KillMode::BehindPlane);
                if (plane != (static_cast<int>(module.Secondary[3]) == static_cast<int>(KillMode::BehindPlane)))
                {
                    module.Secondary = plane ? std::array<float, 4>{0, 1, 0, 0} : std::array<float, 4>{5, 5, 5, 0};
                }
                module.Secondary[3] = static_cast<float>(mode);
                changed = true;
            }
            switch (static_cast<KillMode>(mode))
            {
                case KillMode::InsideSphere:
                case KillMode::OutsideSphere:
                    changed |= ImGui::DragFloat("半径 (m)", &module.Secondary[0], 0.05f, 0, 100000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    break;
                case KillMode::BehindPlane:
                    changed |= ImGui::DragFloat3("平面の法線", module.Secondary.data(), 0.01f);
                    break;
                default:
                    changed |= ImGui::DragFloat3("半分の大きさ (m)", module.Secondary.data(), 0.05f, 0, 100000, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                    break;
            }
            ImGui::TextWrapped("Local Space のエミッターではローカル座標です。消えた粒子は Death Event Spawn の対象になります。");
        }
        if (module.Kind == ModuleKind::MatterSpawnRate)
        {
            // The parameter binding supplies the maximum rate, not the signal mapping.
            auto& settings = module.Secondary;
            constexpr const char* channels[] = {"温度 (K)", "正味熱流 (W)", "反応速度 (mol/s)", "液相質量比"};
            static_assert(std::size(channels) == MatterSpawn::Defaults.size());
            int channel = static_cast<int>(settings[0]);
            if (ImGui::Combo("物質の入力", &channel, channels, IM_ARRAYSIZE(channels)))
            {
                settings = MatterSpawn::Defaults[channel];
                changed = true;
            }
            const auto drawSignal = [&](const char* label, float& value) {
                if (channel == 3)
                    return ImGui::SliderFloat(label, &value, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
                return ImGui::DragFloat(label, &value, channel == 2 ? 0.001f : 0.1f, 0, 0, "%.5g");
            };
            changed |= drawSignal("発生開始値", settings[1]);
            changed |= drawSignal("最大発生時の値", settings[2]);
            changed |= drawSignal("プレビュー入力", settings[3]);
            if (settings[1] >= settings[2])
                ImGui::TextWrapped("最大発生時の値は発生開始値より大きくしてください。");
            ImGui::TextWrapped("シーンでは同じオブジェクトの NaturalScience を使用します。"
                               "未接続時は毎秒0個です。他の Spawn Rate とは加算されます。");
        }
        return changed;
    }

    bool DrawSelection()
    {
        bool changed = false;
        if (PanelTitle("選択", "›##HideRightPanel", "右のパネルをたたむ"))
        {
            document.ShowRight = false;
        }
        auto* emitter = SelectedEmitter();
        if (!emitter)
        {
            char name[256]{};
            snprintf(name, sizeof(name), "%s", document.Data.Name.c_str());
            if (ImGui::InputText("システム名", name, sizeof(name)))
            {
                document.Data.Name = name;
                changed = true;
            }
            changed |= ImGui::InputScalar("乱数シード", ImGuiDataType_U32, &document.Data.Seed);
        }
        if (emitter)
        {
            char name[256]{};
            snprintf(name, sizeof(name), "%s", emitter->Name.c_str());
            if (ImGui::InputText("名前", name, sizeof(name)))
            {
                emitter->Name = name;
                changed = true;
            }
            changed |= ImGui::Checkbox("ローカル空間", &emitter->LocalSpace);
            int backend = static_cast<int>(emitter->Simulation);
            if (ImGui::Combo("シミュレーション", &backend, "CPU\0GPU (参照実装)\0"))
            {
                emitter->Simulation = static_cast<Backend>(backend);
                changed = true;
            }
            if (emitter->Simulation == Backend::GPU)
            {
                ImGui::TextWrapped(
                    "GPU参照実装は各ステップで結果を読み戻します。大量粒子向けの性能最適化は未実施です。");
            }
            int renderer = static_cast<int>(emitter->Renderer);
            if (ImGui::Combo("描画", &renderer, "Sprite\0Mesh\0Ribbon\0"))
            {
                emitter->Renderer = static_cast<RendererKind>(renderer);
                changed = true;
            }
            const auto materialPath = emitter->Material
                ? MaterialManager::Registry().Resolve(emitter->Material).filename().string()
                : std::string("マテリアルをドロップ");
            ImGui::Button(materialPath.c_str());
            if (ImGui::BeginDragDropTarget())
            {
                if (const auto* payload = ImGui::AcceptDragDropPayload(AssetPayloadType);
                    payload && payload->DataSize == sizeof(AssetDragPayload))
                {
                    const auto& asset = *static_cast<const AssetDragPayload*>(payload->Data);
                    if (asset.Type == AssetType::Material)
                    {
                        emitter->Material = asset.Handle;
                        changed = true;
                    }
                }
                ImGui::EndDragDropTarget();
            }
            if (emitter->Material)
            {
                ImGui::SameLine();
                if (ImGui::SmallButton("解除##NiagaraMaterial"))
                {
                    emitter->Material = 0;
                    changed = true;
                }
            }
            changed |= ImGui::DragFloat("開始 (秒)", &emitter->Start, 0.01f, 0.0f, document.Data.Duration, "%.2f",
                                        ImGuiSliderFlags_AlwaysClamp);
            changed |= ImGui::DragFloat("終了 (秒)", &emitter->End, 0.01f, emitter->Start, document.Data.Duration,
                                        "%.2f", ImGuiSliderFlags_AlwaysClamp);
            int maximum = static_cast<int>(emitter->MaxParticles);
            if (ImGui::DragInt("粒子数上限", &maximum, 100.0f, 1, 100000, "%d", ImGuiSliderFlags_AlwaysClamp))
            {
                emitter->MaxParticles = static_cast<uint32_t>(maximum);
                changed = true;
            }
            if (ImGui::Button("複製"))
            {
                DuplicateEmitter(*emitter);
                return true;
            }
            ImGui::SameLine();
            if (ImGui::Button("エミッターを削除"))
            {
                DeleteEmitter(emitter->Id);
                return true;
            }
        }
        auto& modules = emitter ? emitter->Modules : document.Data.Modules;
        if (ImGui::Button("モジュールを追加"))
        {
            ImGui::OpenPopup("ModulePalette");
        }
        if (ImGui::BeginPopup("ModulePalette"))
        {
            if (ModuleKind kind{}; ModulePalette(!emitter, kind))
            {
                auto module = MakeModule(kind);
                module.Id = NextId(document.Data);
                if (!emitter)
                {
                    module.ExecutionStage = Stage::SystemUpdate;
                }
                document.SelectedModule = module.Id;
                modules.push_back(std::move(module));
                changed = true;
            }
            ImGui::EndPopup();
        }
        changed |= DrawModuleList(modules);
        if (auto* module = SelectedModule())
        {
            ImGui::SeparatorText(ModuleName(module->Kind));
            changed |= DrawModuleValues(*module);
            auto iterator = std::find_if(modules.begin(), modules.end(), [&](const auto& item) {
                return item.Id == module->Id;
            });
            const size_t index = static_cast<size_t>(iterator - modules.begin());
            if (ImGui::Button("モジュールを削除"))
            {
                modules.erase(modules.begin() + index);
                document.SelectedModule = 0;
                changed = true;
            }
        }
        return changed;
    }

    bool DrawTimeline()
    {
        bool changed = false;

        if (ImGui::Button(document.Playing ? "一時停止" : "再生"))
        {
            document.Playing = !document.Playing;
        }
        ImGui::SameLine();
        if (ImGui::Button("先頭"))
        {
            Seek(0.0f);
        }
        ImGui::SameLine();
        if (ImGui::Button("-1f"))
        {
            Seek(DisplayTime() - 1.0f / 60.0f);
        }
        ImGui::SameLine();
        if (ImGui::Button("+1f"))
        {
            Seek(DisplayTime() + 1.0f / 60.0f);
        }
        ImGui::SameLine();
        changed |= ImGui::Checkbox("ループ", &document.Data.Loop);
        ImGui::SameLine();
        ImGui::Checkbox("フレームスナップ", &document.Snap);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(85);
        ImGui::DragFloat("速度", &document.Speed, 0.05f, 0.05f, 4.0f, "%.2fx", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(80);
        changed |= ImGui::DragFloat("長さ", &document.Data.Duration, 0.1f, 0.1f, 3600.0f, "%.2fs",
                                    ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine();
        ImGui::Text("%.3f s", DisplayTime());
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const float width = (std::max)(100.0f, ImGui::GetContentRegionAvail().x);
        const float labelWidth = (std::min)(150.0f, width * 0.25f);
        const ImVec2 max(min.x + width, min.y + 27.0f);
        auto* draw = ImGui::GetWindowDrawList();
        TimelineWidgets::Axis axis{min.x + labelWidth, document.ViewStart, document.PixelsPerSecond};
        draw->AddRectFilled(min, max, IM_COL32(20, 21, 25, 255));
        draw->PushClipRect({axis.Left, min.y}, max, true);
        const float major = std::pow(10.0f, std::ceil(std::log10(70.0f / document.PixelsPerSecond)));
        TimelineWidgets::DrawTicks(draw, axis, {axis.Left, min.y}, max, major, major / 5.0f, 0,
                                   ImGui::GetColorU32(ImGuiCol_Text), ImGui::GetColorU32(ImGuiCol_TextDisabled),
                                   [](float time, float step, char* label, size_t count) {
                                       snprintf(label, count, step < 1 ? "%.2fs" : "%.0fs", time);
                                   });
        TimelineWidgets::DrawPlayhead(draw, axis.ToX(DisplayTime()), {axis.Left, min.y}, max,
                                      IM_COL32(240, 190, 80, 255));
        draw->PopClipRect();
        ImGui::SetCursorScreenPos({axis.Left, min.y});
        ImGui::InvisibleButton("NiagaraRuler", {width - labelWidth, 27},
                               ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonMiddle);
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Middle))
        {
            document.ViewStart =
                (std::max)(0.0f, document.ViewStart - ImGui::GetIO().MouseDelta.x / document.PixelsPerSecond);
        }
        if (ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            Seek(TimelineWidgets::ScrubTime(axis, ImGui::GetIO().MousePos.x, document.Data.Duration, document.Snap,
                                            60.0f));
        }
        if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0)
        {
            const float time = axis.ToTime(ImGui::GetIO().MousePos.x);
            document.PixelsPerSecond =
                (std::clamp)(document.PixelsPerSecond * std::pow(1.2f, ImGui::GetIO().MouseWheel), 2.0f, 2000.0f);
            document.ViewStart =
                (std::max)(0.0f, time - (ImGui::GetIO().MousePos.x - axis.Left) / document.PixelsPerSecond);
        }
        ImGui::SetCursorScreenPos({min.x, max.y});
        ImGui::BeginChild("EmitterLanes", {0, (std::max)(50.0f, ImGui::GetContentRegionAvail().y)},
                          ImGuiChildFlags_Borders);
        for (auto& emitter : document.Data.Emitters)
        {
            ImGui::PushID(static_cast<int>(emitter.Id));
            const ImVec2 row = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable(emitter.Name.c_str(), document.SelectedEmitter == emitter.Id, 0,
                                  {labelWidth - 10, 22}))
            {
                document.SelectedEmitter = emitter.Id;
            }
            const float laneMin = (std::max)(axis.Left, axis.ToX(emitter.Start));
            const float laneMax = (std::min)(min.x + width - 16.0f, axis.ToX(emitter.End));
            if (laneMax > laneMin)
            {
                auto* lanes = ImGui::GetWindowDrawList();
                lanes->AddRectFilled({laneMin, row.y + 2}, {laneMax, row.y + 20},
                                     ImGui::GetColorU32(emitter.Enabled ? ImGuiCol_HeaderActive : ImGuiCol_FrameBg), 2);
                ImGui::SetCursorScreenPos({laneMin, row.y});
                ImGui::InvisibleButton("EmitterInterval", {laneMax - laneMin, 22});
                if (ImGui::IsItemHovered())
                {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
                    ImGui::SetItemTooltip("ドラッグで区間を移動 / 両端をドラッグで開始・終了を変更");
                }
                if (ImGui::IsItemActivated())
                {
                    document.SelectedEmitter = emitter.Id;
                    document.IntervalStart = emitter.Start;
                    document.IntervalEnd = emitter.End;
                    document.IntervalMouse = ImGui::GetIO().MousePos.x;
                    document.IntervalEdge =
                        std::abs(document.IntervalMouse - axis.ToX(emitter.Start)) < 7
                            ? -1
                            : (std::abs(document.IntervalMouse - axis.ToX(emitter.End)) < 7 ? 1 : 0);
                }
                if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
                {
                    float offset = (ImGui::GetIO().MousePos.x - document.IntervalMouse) / document.PixelsPerSecond;
                    if (document.Snap)
                    {
                        offset = TimelineWidgets::SnapFrame(offset, 60.0f);
                    }
                    const float previousStart = emitter.Start;
                    const float previousEnd = emitter.End;
                    if (document.IntervalEdge < 0)
                    {
                        emitter.Start = (std::clamp)(document.IntervalStart + offset, 0.0f, emitter.End);
                    }
                    else if (document.IntervalEdge > 0)
                    {
                        emitter.End =
                            (std::clamp)(document.IntervalEnd + offset, emitter.Start, document.Data.Duration);
                    }
                    else
                    {
                        const float span = document.IntervalEnd - document.IntervalStart;
                        emitter.Start = (std::clamp)(document.IntervalStart + offset, 0.0f,
                                                     (std::max)(0.0f, document.Data.Duration - span));
                        emitter.End = emitter.Start + span;
                    }
                    changed |= emitter.Start != previousStart || emitter.End != previousEnd;
                }
            }
            const float head = axis.ToX(DisplayTime());
            if (head >= axis.Left && head < min.x + width - 16.0f)
            {
                ImGui::GetWindowDrawList()->AddLine({head, row.y}, {head, row.y + 22}, IM_COL32(240, 190, 80, 255));
            }
            ImGui::SetCursorScreenPos({row.x, row.y + 24});
            ImGui::Dummy({0.0f, 0.0f});
            ImGui::PopID();
        }
        ImGui::EndChild();
        return changed;
    }
    // ---- レイアウト：左（プレビュー / パラメーター）、中央（概要 / グラフ + 下段）、右（選択）
    // 再生バー（下段をたたんだときの 1 行）
    void DrawPlayBar()
    {
        GraphUI::ToolbarScope toolbar;
        using VectorIcons::Icon;
        if (GraphUI::IconButton("PlayPause", document.Playing ? Icon::Pause : Icon::Play,
                                document.Playing ? "一時停止" : "再生"))
        {
            document.Playing = !document.Playing;
        }
        ImGui::SameLine();
        if (GraphUI::IconButton("Rewind", Icon::Rewind, "先頭"))
        {
            Seek(0.0f);
        }
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("%.2f / %.2f 秒", DisplayTime(), document.Data.Duration);
    }

    bool DrawBottomPanel()
    {
        bool changed = false;
        if (!document.ShowBottom)
        {
            DrawPlayBar();
            ImGui::SameLine();
            const char* label = "▴ タイムライン";
            const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(label).x -
                            ImGui::GetStyle().FramePadding.x * 2.0f;
            ImGui::SetCursorPosX((std::max)(x, ImGui::GetCursorPosX()));
            if (ImGui::SmallButton(label))
            {
                document.ShowBottom = true;
            }
            ImGui::SetItemTooltip("タイムライン / カーブ / ログを開く");
            return false;
        }
        if (ImGui::BeginTabBar("NiagaraBottomTabs"))
        {
            if (ImGui::BeginTabItem("タイムライン"))
            {
                changed |= DrawTimeline();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("カーブ"))
            {
                auto* module = SelectedModule();
                if (module && (module->Kind == ModuleKind::ColorOverLife || module->Kind == ModuleKind::ScaleOverLife))
                {
                    changed |= DrawCurve(*module);
                }
                else
                {
                    ImGui::TextDisabled("Color Over Life / Scale Over Lifeを選択してください。");
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("ログ"))
            {
                ImGui::TextWrapped("%s", document.Diagnostic.empty() ? "システム検証: エラーなし"
                                                                     : document.Diagnostic.c_str());
                if (!document.Preview.Diagnostic().empty())
                {
                    ImGui::TextWrapped("%s", document.Preview.Diagnostic().c_str());
                }
                if (!NiagaraRenderer::LastError().empty())
                {
                    ImGui::TextWrapped("%s", NiagaraRenderer::LastError().c_str());
                }
                if (!document.Status.empty())
                {
                    ImGui::TextWrapped("%s", document.Status.c_str());
                }
                ImGui::EndTabItem();
            }
            if (ImGui::TabItemButton("▾", ImGuiTabItemFlags_Trailing))
            {
                document.ShowBottom = false;
            }
            ImGui::SetItemTooltip("下段をたたむ（再生バーだけにする）");
            ImGui::EndTabBar();
        }
        return changed;
    }

    // モジュールグラフ：パンくずリスト（システム › エミッター › モジュール）とキャンバス
    bool DrawModuleGraph()
    {
        auto* module = SelectedModule();
        const auto* emitter = SelectedEmitter();
        std::vector<std::string> crumbs{document.Data.Name};
        if (emitter)
        {
            crumbs.push_back(emitter->Name);
        }
        if (module)
        {
            crumbs.push_back(ModuleName(module->Kind));
        }
        if (const int clicked = GraphUI::Breadcrumb(crumbs); clicked == 0)
        {
            document.SelectedEmitter = document.SelectedModule = 0;
            document.SelectOverviewTab = true;
        }
        else if (clicked == 1 && emitter)
        {
            document.SelectedModule = 0;
            document.SelectOverviewTab = true;
        }
        if (!module || module->Kind != ModuleKind::CustomGraph)
        {
            ImGui::TextWrapped("Custom Graphモジュールを追加・選択すると、マテリアルと共通のノードで粒子処理を編集できます。");
            return false;
        }
        if (!document.GraphContext || document.GraphModule != module->Id)
        {
            ClearGraphContext();
            Nodes::Config config;
            config.SettingsFile = nullptr;
            document.GraphContext = Nodes::CreateEditor(&config);
            document.GraphModule = module->Id;
            Nodes::SetCurrentEditor(document.GraphContext);
            for (const auto& node : module->Graph.Nodes)
            {
                Nodes::SetNodePosition(Nodes::NodeId(node.Id), {node.Position[0], node.Position[1]});
                if (node.Kind == MaterialNodeKind::Group)
                {
                    Nodes::SetGroupSize(Nodes::NodeId(node.Id), {node.GroupSize[0], node.GroupSize[1]});
                }
            }
            Nodes::SetCurrentEditor(nullptr);
        }
        NiagaraGraph::ViewState view{document.Maximized, document.ShowMinimap, document.ShowGraphValues};
        NiagaraGraph::Source source{document.Data, nullptr, document.Preview.Time()};
        for (const auto& particle : document.Preview.Particles())
        {
            if (!emitter || particle.EmitterId == emitter->Id)
            {
                source.Particle = &particle;
                break;
            }
        }
        return NiagaraGraph::Draw(*module, document.GraphContext, document.Diagnostic, view, source);
    }

    bool DrawCenterPanel(float height)
    {
        bool changed = false;
        const bool bottomVisible = !document.Maximized;
        const float collapsedBottom = ImGui::GetFrameHeight() + ImGui::GetStyle().WindowPadding.y * 2.0f + 2.0f;
        const float bottomHeight = !bottomVisible        ? 0.0f
                                   : document.ShowBottom ? (std::clamp)(height * 0.28f, 165.0f, 260.0f)
                                                         : collapsedBottom;
        const float spacing = bottomVisible ? ImGui::GetStyle().ItemSpacing.y : 0.0f;
        // パネルの開閉で外側のテーブル ID が変わっても、タブの選択状態を保つため ID の基点を固定する
        ImGui::PushOverrideID(ImHashStr("NiagaraCenterPanel"));
        ImGui::BeginChild("OverviewAndGraph", {0, (std::max)(100.0f, height - bottomHeight - spacing)},
                          ImGuiChildFlags_Borders);
        if (ImGui::BeginTabBar("NiagaraCenter"))
        {
            const auto overviewFlags = document.SelectOverviewTab ? ImGuiTabItemFlags_SetSelected : ImGuiTabItemFlags_None;
            document.SelectOverviewTab = false;
            if (ImGui::BeginTabItem("システム概要", nullptr, overviewFlags))
            {
                document.GraphView = false;
                changed |= DrawOverview();
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("モジュールグラフ"))
            {
                document.GraphView = true;
                changed |= DrawModuleGraph();
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
        if (bottomVisible)
        {
            ImGui::BeginChild("NiagaraBottomPanel", {0, bottomHeight}, ImGuiChildFlags_Borders,
                              document.ShowBottom ? 0 : ImGuiWindowFlags_NoScrollbar);
            changed |= DrawBottomPanel();
            ImGui::EndChild();
        }
        ImGui::PopID();
        return changed;
    }

    bool DrawLeftPanel(float height)
    {
        const float previewHeight = (std::max)(160.0f, height * 0.55f);
        ImGui::BeginChild("NiagaraPreviewPanel", {0, previewHeight}, ImGuiChildFlags_Borders);
        DrawPreview();
        ImGui::EndChild();
        ImGui::BeginChild("NiagaraParametersPanel",
                          {0, (std::max)(80.0f, height - previewHeight - ImGui::GetStyle().ItemSpacing.y)},
                          ImGuiChildFlags_Borders);
        const bool changed = DrawParameters();
        ImGui::EndChild();
        return changed;
    }

    bool DrawWorkspace(float height)
    {
        bool changed = false;
        const bool maximized = document.Maximized;
        const bool showLeft = document.ShowLeft && !maximized;
        const bool showRight = document.ShowRight && !maximized;
        const float strip = ImGui::GetFrameHeight();
        // たたんだパネルは細い帯になる（押すと開く）
        if (!maximized && !document.ShowLeft)
        {
            if (GraphUI::CollapsedPanelStrip("##ShowLeftPanels", "›", height))
            {
                document.ShowLeft = true;
            }
            ImGui::SetItemTooltip("プレビュー / パラメーターを開く");
            ImGui::SameLine(0, 2);
        }
        const float rightStrip = (!maximized && !document.ShowRight) ? strip + 2.0f : 0.0f;
        const int columns = 1 + (showLeft ? 1 : 0) + (showRight ? 1 : 0);
        char tableId[40];
        snprintf(tableId, sizeof(tableId), "NiagaraLayout%d%d", showLeft ? 1 : 0, showRight ? 1 : 0);
        const float width = (std::max)(200.0f, ImGui::GetContentRegionAvail().x - rightStrip);
        if (ImGui::BeginTable(tableId, columns, ImGuiTableFlags_Resizable | ImGuiTableFlags_BordersInnerV, {width, height}))
        {
            if (showLeft)
            {
                ImGui::TableSetupColumn("Left", ImGuiTableColumnFlags_WidthStretch, 0.24f);
            }
            ImGui::TableSetupColumn("Center", ImGuiTableColumnFlags_WidthStretch, 0.52f);
            if (showRight)
            {
                ImGui::TableSetupColumn("Right", ImGuiTableColumnFlags_WidthStretch, 0.24f);
            }
            ImGui::TableNextRow();
            int column = 0;
            if (showLeft)
            {
                ImGui::TableSetColumnIndex(column++);
                changed |= DrawLeftPanel(height);
            }
            ImGui::TableSetColumnIndex(column++);
            changed |= DrawCenterPanel(height);
            if (showRight)
            {
                ImGui::TableSetColumnIndex(column++);
                ImGui::BeginChild("NiagaraSelection", {0, height}, ImGuiChildFlags_Borders);
                changed |= DrawSelection();
                ImGui::EndChild();
            }
            ImGui::EndTable();
        }
        if (rightStrip > 0.0f)
        {
            ImGui::SameLine(0, 2);
            if (GraphUI::CollapsedPanelStrip("##ShowRightPanel", "‹", height))
            {
                document.ShowRight = true;
            }
            ImGui::SetItemTooltip("選択パネルを開く");
        }
        return changed;
    }

    GraphUI::StatusInfo BuildStatus()
    {
        GraphUI::StatusInfo status;
        status.Dirty = document.Dirty;
        status.Message = document.Preview.Seeking() ? std::string("シーク位置を再計算中…") : document.Status;
        status.Error = !document.Diagnostic.empty() ? document.Diagnostic : document.Preview.Diagnostic();
        if (!document.Loaded)
        {
            return status;
        }
        if (const auto* module = SelectedModule(); document.GraphView && module && module->Kind == ModuleKind::CustomGraph)
        {
            status.NodeCount = static_cast<int>(module->Graph.Nodes.size());
            status.LinkCount = static_cast<int>(module->Graph.Links.size());
        }
        char text[96];
        snprintf(text, sizeof(text), "粒子 %zu · エミッター %zu", document.Preview.Particles().size(),
                 document.Data.Emitters.size());
        status.Cost = text;
        return status;
    }
}

void NiagaraWindow::Open(const std::filesystem::path& path)
{
    if (document.Dirty)
    {
        document.PendingPath = path;
        document.PendingClose = document.PendingNew = document.PendingQuit = false;
        document.ConfirmSwitch = true;
    }
    else
    {
        LoadDocument(path);
    }
    windowState.Minimized = false;
    ImGui::SetWindowFocus("Niagara###NiagaraWindow");
}

void NiagaraWindow::Draw(bool* open)
{
    if (!open || !*open)
    {
        document.Focused = false;
        return;
    }
    document.LastDrawFrame = ImGui::GetFrameCount();
    EditorStyle editorStyle;
    const auto workSize = ImGui::GetMainViewport()->WorkSize;
    ImGui::SetNextWindowSize({(std::min)(1600.0f, workSize.x * 0.95f), (std::min)(950.0f, workSize.y * 0.95f)},
                             ImGuiCond_FirstUseEver);
    ApplyWindowGeometry();
    bool visible = *open;
    const bool contentDrawerOpen = EditorWorkspaceManager::Get().Registry().IsContentDrawerOpen();
    const ImGuiWindowFlags flags = ImGuiWindowFlags_MenuBar |
                                   (contentDrawerOpen ? ImGuiWindowFlags_NoBringToFrontOnFocus : 0) |
                                   (document.Dirty ? ImGuiWindowFlags_UnsavedDocument : 0) |
                                   (windowState.Maximized ? ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize : 0);
    const bool expanded = ImGui::Begin("Niagara###NiagaraWindow", &visible, flags);
    windowState.Minimized = ImGui::IsWindowCollapsed();
    DrawWindowControls();
    if (!expanded)
    {
        document.Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
        ImGui::End();
        if (!visible && !document.Dirty)
        {
            *open = false;
        }
        else if (!visible)
        {
            document.PendingClose = document.ConfirmSwitch = true;
        }
        return;
    }
    if (!visible)
    {
        if (document.Dirty)
        {
            document.PendingClose = document.ConfirmSwitch = true;
        }
        else
        {
            *open = false;
        }
    }
    document.Focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (ImGui::BeginMenuBar())
    {
        if (ImGui::BeginMenu("ファイル"))
        {
            if (ImGui::MenuItem("新規"))
            {
                RequestNewDocument();
            }
            if (ImGui::MenuItem("開く..."))
            {
                RequestOpenDocument();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("保存", "Ctrl+S", false, document.Loaded))
            {
                SaveDocument();
            }
            if (ImGui::MenuItem("別名で保存", "Ctrl+Shift+S", false, document.Loaded))
            {
                SaveDocument(true);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("編集"))
        {
            if (ImGui::MenuItem("元に戻す", "Ctrl+Z", false, !document.Undo.empty() || document.EditStart.has_value()))
            {
                History(false);
            }
            if (ImGui::MenuItem("やり直す", "Ctrl+Y", false, !document.Redo.empty()))
            {
                History(true);
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("表示"))
        {
            ImGui::MenuItem("プレビューのグリッド", nullptr, &document.ShowGrid);
            ImGui::Separator();
            ImGui::MenuItem("左のパネル（プレビュー / パラメーター）", nullptr, &document.ShowLeft);
            ImGui::MenuItem("右のパネル（選択）", nullptr, &document.ShowRight);
            ImGui::MenuItem("下段（タイムライン）", nullptr, &document.ShowBottom);
            ImGui::MenuItem("ミニマップ", nullptr, &document.ShowMinimap);
            ImGui::MenuItem("グラフを最大化", nullptr, &document.Maximized);
            ImGui::EndMenu();
        }
        ImGui::EndMenuBar();
    }
    DrawToolbar();
    ImGui::Separator();
    if (document.Loaded)
    {
        if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && ImGui::GetIO().KeyCtrl)
        {
            if (ImGui::IsKeyPressed(ImGuiKey_S))
            {
                SaveDocument(ImGui::GetIO().KeyShift);
            }
            if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Z))
            {
                History(ImGui::GetIO().KeyShift);
            }
            if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Y))
            {
                History(true);
            }
        }
        const System before = document.Data;
        bool changed = false;
        if (document.Preview.Seeking())
        {
            // シーク中だけ 1 行使う（中断ボタン）
            ImGui::TextDisabled("シーク位置を再計算中…");
            ImGui::SameLine();
            if (ImGui::SmallButton("シークを中断"))
            {
                Seek(document.Preview.Time());
            }
        }
        const float fullHeight =
            (std::max)(240.0f, ImGui::GetContentRegionAvail().y - GraphUI::StatusBarHeight() - 4.0f);
        changed |= DrawWorkspace(fullHeight);
        if (changed)
        {
            if (!document.EditStart)
            {
                document.EditStart = before;
            }
            document.Redo.clear();
            document.Dirty = true;
            document.RuntimeDirty = true;
        }
        if (!ImGui::IsAnyItemActive())
        {
            FinishEdit();
            if (document.RuntimeDirty)
            {
                RefreshRuntime();
                document.RuntimeDirty = false;
            }
        }
        if (document.Preview.Failed())
        {
            document.Playing = false;
        }
        if (document.LastUpdateFrame != ImGui::GetFrameCount())
        {
            document.LastUpdateFrame = ImGui::GetFrameCount();
            document.Preview.SetMatterInput(Niagara::MatterSpawn::Preview());
            document.Preview.UpdateSeek(60);
            if (document.Playing && !document.Preview.Seeking())
            {
                document.Preview.Advance((std::min)(ImGui::GetIO().DeltaTime, 0.1f) * document.Speed);
            }
        }
    }
    else
    {
        ImGui::Spacing();
        ImGui::TextWrapped(
            "Niagaraシステムを新規作成するか、アセットブラウザーで.naiagaraファイルをダブルクリックしてください。");
    }
    // ステータスバー（保存状態 / 粒子数 / メッセージ）。マテリアルグラフと同じ位置・書式
    const float statusY = ImGui::GetWindowContentRegionMax().y - GraphUI::StatusBarHeight();
    if (ImGui::GetCursorPosY() < statusY)
    {
        ImGui::SetCursorPosY(statusY);
    }
    GraphUI::StatusBar(BuildStatus());
    ConfirmPending(open);
    ImGui::End();
}

void NiagaraWindow::Shutdown()
{
    ClearGraphContext();
    if (document.OverviewContext)
    {
        Nodes::DestroyEditor(document.OverviewContext);
    }
    document = Document{};
}

bool NiagaraWindow::HasFocus()
{
    return document.Focused && document.LastDrawFrame >= ImGui::GetFrameCount() - 1;
}

bool NiagaraWindow::CanQuit()
{
    if (!document.Dirty)
    {
        return true;
    }
    document.PendingQuit = true;
    document.PendingClose = document.PendingNew = false;
    document.ConfirmSwitch = true;
    return false;
}
