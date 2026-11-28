#include "pch.h"
#include "editorworkspace.h"
#include "materialasset.h"
#include "editorpreferences.h"
#include "niagarawindow.h"
#include <imgui_internal.h>
#include <json/json.h>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace
{
    constexpr const char* WorkspacePath = "Save/editor_workspaces.json";
    constexpr size_t MaxWorkspaces = 64;

    bool Contains(const std::vector<std::string>& values, const std::string& value)
    {
        return std::find(values.begin(), values.end(), value) != values.end();
    }

    // 最大化 / 元に戻すボタン。専用の行は作らず、既存のタブバー（ドッキング時）または
    // タイトルバー（フローティング / 最大化時）の右端に重ねて描く。常に表示する。
    // 戻り値: このフレームでクリックされたら true
    bool DrawMaximizeButtonOnTitle(ImGuiWindow* window, bool maximized)
    {
        ImGuiContext& g = *ImGui::GetCurrentContext();
        ImGuiWindow* host = window;
        ImRect bar = window->TitleBarRect();
        float rightInset = g.Style.FramePadding.x + g.FontSize + g.Style.ItemInnerSpacing.x; // タイトルバーの閉じるボタンの左
        if (window->DockNode && window->DockNode->HostWindow)
        {
            // ドッキング中：ホストウィンドウのタブバー。右端の空き領域に置く
            host = window->DockNode->HostWindow;
            ImGuiDockNode* node = window->DockNode;
            if (node->TabBar && !node->IsHiddenTabBar())
            {
                bar = node->TabBar->BarRect;
            }
            else
            {
                bar = host->TitleBarRect();
            }
            rightInset = g.Style.FramePadding.x;
        }
        const float height = bar.GetHeight();
        if (height <= 0.0f || bar.GetWidth() < height * 2.0f)
        {
            return false;
        }
        const float size = height - 2.0f;
        const ImVec2 topLeft(bar.Max.x - rightInset - size, bar.Min.y + 1.0f);
        const ImRect rect(topLeft, ImVec2(topLeft.x + size, topLeft.y + size));

        const ImGuiIO& io = g.IO;
        const bool windowHovered = g.HoveredWindow == host || g.HoveredWindow == window;
        const bool hovered = windowHovered && rect.Contains(io.MousePos);
        const bool pressedInside = rect.Contains(io.MouseClickedPos[0]);
        const bool held = hovered && pressedInside && io.MouseDown[0];

        ImDrawList* draw = host->DrawList;
        draw->PushClipRect(bar.Min, bar.Max, false);
        if (held || hovered)
        {
            draw->AddRectFilled(rect.Min, rect.Max,
                                ImGui::GetColorU32(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered),
                                g.Style.FrameRounding);
        }
        const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text, hovered ? 1.0f : 0.75f);
        const ImVec2 center((rect.Min.x + rect.Max.x) * 0.5f, (rect.Min.y + rect.Max.y) * 0.5f);
        const float half = ImFloor(size * 0.22f);
        const float thickness = (std::max)(1.0f, ImFloor(size / 14.0f));
        if (!maximized)
        {
            draw->AddRect(ImVec2(center.x - half, center.y - half), ImVec2(center.x + half, center.y + half), color,
                          0.0f, 0, thickness);
        }
        else
        {
            // 重なった 2 枚の四角で「元に戻す」を表す
            const float inner = ImFloor(half * 0.8f);
            const float shift = ImFloor(half * 0.45f);
            draw->AddRect(ImVec2(center.x - inner + shift, center.y - inner - shift),
                          ImVec2(center.x + inner + shift, center.y + inner - shift), color, 0.0f, 0, thickness);
            draw->AddRectFilled(ImVec2(center.x - inner - shift, center.y - inner + shift),
                                ImVec2(center.x + inner - shift, center.y + inner + shift),
                                ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_TitleBgActive));
            draw->AddRect(ImVec2(center.x - inner - shift, center.y - inner + shift),
                          ImVec2(center.x + inner - shift, center.y + inner + shift), color, 0.0f, 0, thickness);
        }
        draw->PopClipRect();

        if (hovered && !io.MouseDown[0])
        {
            ImGui::SetTooltip("%s", maximized ? "元の配置に戻す (Shift+Space)" : "この領域を最大化 (Shift+Space)");
        }
        // 押した場所が同じボタン内で、ほとんど動かさずに離したときだけクリック扱い（タブのドラッグ操作と衝突させない）
        const ImVec2 moved(io.MousePos.x - io.MouseClickedPos[0].x, io.MousePos.y - io.MouseClickedPos[0].y);
        return hovered && pressedInside && io.MouseReleased[0] && (moved.x * moved.x + moved.y * moved.y) < 16.0f;
    }
}

void EditorWindowRegistry::RegisterWindow(EditorWindowDefinition definition)
{
    if (definition.Id.empty() || !definition.Visible)
    {
        return;
    }
    for (auto& window : m_Windows)
    {
        if (window.Id == definition.Id)
        {
            window = std::move(definition);
            return;
        }
    }
    m_Windows.push_back(std::move(definition));
}

void EditorWindowRegistry::UnregisterWindow(const std::string& id)
{
    std::erase_if(m_Windows, [&](const auto& window) {
        return window.Id == id;
    });
}

void EditorWindowRegistry::ShowWindow(const std::string& id)
{
    for (const auto& window : m_Windows)
    {
        if (window.Id == id)
        {
            *window.Visible = true;
        }
    }
}

void EditorWindowRegistry::HideWindow(const std::string& id)
{
    for (const auto& window : m_Windows)
    {
        if (window.Id == id)
        {
            *window.Visible = false;
        }
    }
}

void EditorWindowRegistry::ShowEditorType(const std::string& id)
{
    auto& workspaces = EditorWorkspaceManager::Get();
    if (!workspaces.IsAreaDrawn(id))
    {
        workspaces.RequestMaximize(id);
    }
    if (IsTypeVisible(id))
    {
        return;
    }
    ShowWindow(id);
    m_PendingTypes[id] = id;
}

void EditorWindowRegistry::ToggleDrawer(const std::string& id)
{
    if (m_ContentDrawerOpen && m_DrawerId == id)
    {
        m_ContentDrawerOpen = false;
        return;
    }
    m_DrawerId = id;
    m_ContentDrawerOpen = true;
    m_FocusContentDrawer = true;
}

void EditorWindowRegistry::HandleContentBrowserShortcut(bool available)
{
    const auto& io = ImGui::GetIO();
    if (!available)
    {
        m_ContentDrawerOpen = false;
        return;
    }
    const bool popupOpen = ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if (io.WantTextInput || popupOpen)
    {
        return;
    }
    // Ctrl+Space（UE のコンテンツドロワー）/ Shift+C（従来）
    if (!ImGui::IsAnyItemActive() &&
        ((io.KeyCtrl && !io.KeyAlt && !io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_Space, false)) ||
         (!io.KeyCtrl && !io.KeyAlt && io.KeyShift && ImGui::IsKeyPressed(ImGuiKey_C, false))))
    {
        ToggleDrawer("assets");
    }
    if (m_ContentDrawerOpen && !ImGui::GetDragDropPayload() && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        m_ContentDrawerOpen = false;
    }
}

void EditorWindowRegistry::DrawVisibleWindows()
{
    auto& workspaces = EditorWorkspaceManager::Get();
    const bool materialMaximized = std::any_of(m_Windows.begin(), m_Windows.end(), [&](const auto& area) {
        const auto selected = m_AreaTypes.find(area.Id);
        const auto& typeId = selected == m_AreaTypes.end() ? area.Id : selected->second;
        return *area.Visible && workspaces.IsMaximized(area.Id) && typeId == "material";
    });
    (void)materialMaximized;
    // ドロワーはどの Workspace でも使える（UE と同じ）
    HandleContentBrowserShortcut(true);
    for (const auto& area : m_Windows)
    {
        if (!*area.Visible || !area.Draw || !EditorWorkspaceManager::Get().IsAreaDrawn(area.Id))
        {
            continue;
        }
        const auto selected = m_AreaTypes.find(area.Id);
        const auto& typeId = selected == m_AreaTypes.end() ? area.Id : selected->second;
        const auto renderer = std::find_if(m_Windows.begin(), m_Windows.end(), [&](const auto& type) {
            return type.Id == typeId && type.Draw;
        });
        m_DrawingArea = &area;
        if (renderer != m_Windows.end())
        {
            const bool sourceVisible = *renderer->Visible;
            *renderer->Visible = true;
            renderer->Draw();
            if (renderer->Visible != area.Visible)
            {
                *renderer->Visible = sourceVisible;
            }
        }
        else
        {
            area.Draw();
        }
        m_DrawingArea = nullptr;
    }
    if (m_ContentDrawerOpen)
    {
        const auto browser = std::find_if(m_Windows.begin(), m_Windows.end(), [&](const auto& window) {
            return window.Id == m_DrawerId;
        });
        if (browser != m_Windows.end() && browser->Draw)
        {
            if (m_FocusContentDrawer)
            {
                ImGui::SetNextWindowFocus();
            }
            // 通常のウィンドウの表示設定・ドッキング配置を変更せず、同じ内容を一時表示する。
            const bool sourceVisible = *browser->Visible;
            *browser->Visible = true;
            m_DrawingContentDrawer = true;
            browser->Draw();
            m_DrawingContentDrawer = false;
            *browser->Visible = sourceVisible;
            // UE と同じく、ドロワーの外をクリックしたら閉じる（ドラッグ中のアセットは除く）
            ImGuiContext& context = *GImGui;
            ImGuiWindow* drawer = ImGui::FindWindowByName("###EditorDrawer");
            const bool overDrawer = drawer && context.HoveredWindow && context.HoveredWindow->RootWindow == drawer;
            const bool popupOpen =
                ImGui::IsPopupOpen(nullptr, ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
            if (!m_FocusContentDrawer && !overDrawer && !popupOpen && !ImGui::GetDragDropPayload() &&
                (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) &&
                !EditorWindowRegistry::s_DrawerToggleClicked)
            {
                m_ContentDrawerOpen = false;
            }
        }
        else
        {
            m_ContentDrawerOpen = false;
        }
    }
    m_FocusContentDrawer = false;
    s_DrawerToggleClicked = false;
}

std::string EditorWindowRegistry::AreaTitle(const EditorWindowDefinition& area) const
{
    const auto selected = m_AreaTypes.find(area.Id);
    const auto& typeId = selected == m_AreaTypes.end() ? area.Id : selected->second;
    const auto type = std::find_if(m_Windows.begin(), m_Windows.end(), [&](const auto& window) {
        return window.Id == typeId;
    });
    return (type == m_Windows.end() ? area.Label : type->Label) + "###EditorArea_" + area.Id;
}

void EditorWindowRegistry::RestoreAreaTypes(const std::unordered_map<std::string, std::string>& types)
{
    m_AreaTypes.clear();
    m_PendingTypes.clear();
    for (const auto& [area, type] : types)
    {
        const auto known = std::find_if(m_Windows.begin(), m_Windows.end(), [&](const auto& window) {
            return window.Id == type && window.Draw;
        });
        if (known != m_Windows.end())
        {
            m_AreaTypes.emplace(area, type);
        }
    }
}

void EditorWindowRegistry::ApplyPendingTypes()
{
    for (const auto& [area, type] : m_PendingTypes)
    {
        m_AreaTypes[area] = type;
    }
    m_PendingTypes.clear();
}

bool EditorWindowRegistry::IsTypeVisible(const std::string& id) const
{
    for (const auto& area : m_Windows)
    {
        const auto selected = m_AreaTypes.find(area.Id);
        if (*area.Visible && EditorWorkspaceManager::Get().IsAreaDrawn(area.Id) &&
            (selected == m_AreaTypes.end() ? area.Id : selected->second) == id)
        {
            return true;
        }
    }
    return false;
}

bool EditorWindowRegistry::BeginEditorWindow(const char* title, bool* open, ImGuiWindowFlags flags)
{
    auto& registry = EditorWorkspaceManager::Get().Registry();
    const auto* area = registry.m_DrawingArea;
    if (registry.m_DrawingContentDrawer)
    {
        auto& workspaces = EditorWorkspaceManager::Get();
        const ImVec2 position = workspaces.AreaWorkPosition();
        const ImVec2 size = workspaces.AreaWorkSize();
        const float height = (std::min)(size.y, (std::max)(160.0f, size.y * 0.35f));
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowViewport(ImGui::GetMainViewport()->ID);
        ImGui::SetNextWindowPos(ImVec2(position.x, position.y + size.y - height));
        ImGui::SetNextWindowSize(ImVec2((std::max)(size.x, 1.0f), (std::max)(height, 1.0f)));
        flags &= ~ImGuiWindowFlags_AlwaysAutoResize;
        flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                 ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse;
        const char* drawerTitle = registry.m_DrawerId == "console" ? "出力ログ###EditorDrawer"
                                                                   : "コンテンツドロワー（Ctrl+Space で閉じる）###EditorDrawer";
        return ImGui::Begin(drawerTitle, &registry.m_ContentDrawerOpen, flags);
    }
    if (!area)
    {
        return ImGui::Begin(title, open, flags);
    }
    auto& workspaces = EditorWorkspaceManager::Get();
    if (workspaces.IsMaximized(area->Id))
    {
        ImGui::SetNextWindowDockID(0, ImGuiCond_Always);
        ImGui::SetNextWindowPos(workspaces.AreaWorkPosition());
        ImGui::SetNextWindowSize(workspaces.AreaWorkSize());
        flags &= ~ImGuiWindowFlags_AlwaysAutoResize;
        flags |= ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
        if (registry.m_ContentDrawerOpen)
        {
            // グラフへ戻っても、下部ブラウザを最大化ウィンドウの後ろへ隠さない。
            flags |= ImGuiWindowFlags_NoBringToFrontOnFocus;
        }
    }
    const auto label = registry.AreaTitle(*area);
    // Area owns visibility. Changing editor type does not close its source editor's other areas.
    const bool expanded = ImGui::Begin(label.c_str(), area->Visible, flags);
    // #1 UE と同じく、タブ（ドッキング時）/ タイトルバーの右クリックでエディタータイプの切り替えと最大化。
    //  Begin 直後の「最後のアイテム」はドッキング中ならタブ、浮いていればタイトルバー
    if (ImGui::BeginPopupContextItem("##AreaTabMenu"))
    {
        const auto selectedType = registry.m_AreaTypes.find(area->Id);
        const auto& currentType = selectedType == registry.m_AreaTypes.end() ? area->Id : selectedType->second;
        ImGui::TextDisabled("エディタータイプ");
        for (const auto& type : registry.m_Windows)
        {
            if (!type.Draw)
            {
                continue;
            }
            if (ImGui::MenuItem(type.Label.c_str(), nullptr, type.Id == currentType))
            {
                registry.m_PendingTypes[area->Id] = type.Id;
            }
        }
        ImGui::Separator();
        const bool maximizedNow = workspaces.IsMaximized(area->Id);
        if (ImGui::MenuItem(maximizedNow ? "元の配置に戻す" : "この領域を最大化", "Shift+Space"))
        {
            workspaces.RequestMaximize(area->Id);
        }
        ImGui::MenuItem("パネルヘッダーを表示", nullptr, &EditorPreferences::Get().ShowAreaHeaders);
        ImGui::Separator();
        if (ImGui::MenuItem("閉じる"))
        {
            *area->Visible = false;
        }
        ImGui::EndPopup();
    }
    if (!*area->Visible && workspaces.IsMaximized(area->Id))
    {
        workspaces.RequestMaximize(area->Id);
    }
    if (!expanded)
    {
        return false;
    }
    ImGuiWindow* window = ImGui::GetCurrentWindow();
    if (window->DockId == 0 && !workspaces.IsMaximized(area->Id))
    {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        const ImVec2 available = viewport->WorkSize;
        const ImVec2 size(ImMin(window->Size.x, available.x), ImMin(window->Size.y, available.y));
        const ImVec2 maximum(viewport->WorkPos.x + available.x - size.x, viewport->WorkPos.y + available.y - size.y);
        const ImVec2 position(ImClamp(window->Pos.x, viewport->WorkPos.x, maximum.x),
                              ImClamp(window->Pos.y, viewport->WorkPos.y, maximum.y));
        if (size.x != window->Size.x || size.y != window->Size.y)
        {
            ImGui::SetWindowSize(size);
        }
        if (position.x != window->Pos.x || position.y != window->Pos.y)
        {
            ImGui::SetWindowPos(position);
        }
    }
    const bool shiftSpace = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
                            !ImGui::GetIO().WantTextInput && ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl &&
                            ImGui::IsKeyPressed(ImGuiKey_Space, false);
    if (shiftSpace)
    {
        workspaces.RequestMaximize(area->Id);
    }
    // 最大化ボタンは常にタブバー / タイトルバーの右端に表示する（専用ヘッダー行は使わない）
    if (DrawMaximizeButtonOnTitle(window, workspaces.IsMaximized(area->Id)))
    {
        workspaces.RequestMaximize(area->Id);
    }
    if (!EditorPreferences::Get().ShowAreaHeaders)
    {
        // ヘッダー非表示（既定）：タブの右クリックでエディタータイプを切り替え。Shift+Space / 右上のボタンで最大化
        return true;
    }
    // Blender のエリアヘッダーのように、1 行・小さめのフレームで表示する（エディタータイプ切替のみ）
    const float uiScale = EditorPreferences::Get().UiScale;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(6.0f * uiScale, 1.0f * uiScale));
    ImGui::SetNextItemWidth((std::max)(1.0f, (std::min)(200.0f * uiScale, ImGui::GetContentRegionAvail().x)));
    const auto selected = registry.m_AreaTypes.find(area->Id);
    const auto& typeId = selected == registry.m_AreaTypes.end() ? area->Id : selected->second;
    if (ImGui::BeginCombo("##EditorType", label.substr(0, label.find("###")).c_str(), ImGuiComboFlags_HeightLarge))
    {
        for (const auto& type : registry.m_Windows)
        {
            if (!type.Draw)
            {
                continue;
            }
            if (ImGui::Selectable(type.Label.c_str(), type.Id == typeId))
            {
                registry.m_PendingTypes[area->Id] = type.Id;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("エディタータイプ: 配置とサイズを維持して、この領域の機能を切り替えます");
    ImGui::PopStyleVar();
    ImGui::Separator();
    return true;
}

void EditorWindowRegistry::DrawWindowMenu()
{
    // 1 項目：エリアのエディタータイプを切り替えていれば「エリア名 / 今のタイプ」と出す
    auto drawItem = [&](const EditorWindowDefinition& window) {
        ImGui::PushID(window.Id.c_str());
        std::string label = window.Label;
        const auto selected = m_AreaTypes.find(window.Id);
        if (selected != m_AreaTypes.end() && selected->second != window.Id)
        {
            const auto type = std::find_if(m_Windows.begin(), m_Windows.end(), [&](const auto& candidate) {
                return candidate.Id == selected->second;
            });
            if (type != m_Windows.end())
            {
                label += " / " + type->Label;
            }
        }
        ImGui::MenuItem(label.c_str(), nullptr, window.Visible);
        ImGui::PopID();
    };
    auto drawGroup = [&](const char* group) {
        for (const auto& window : m_Windows)
        {
            if (window.MenuGroup == group)
            {
                drawItem(window);
            }
        }
    };

    // 30 を超えるウィンドウを 1 列に並べると探せないので、用途ごとに見出しで区切る
    using namespace EditorWindowGroup;
    for (const char* group : {kScene, kAuthoring, kRendering, kSettings})
    {
        ImGui::SeparatorText(group);
        drawGroup(group);
    }
    ImGui::Separator();
    if (ImGui::BeginMenu(kDebug))
    {
        drawGroup(kDebug);
        ImGui::EndMenu();
    }

    // 見出しを指定せずに登録されたウィンドウ（拡張など）も必ずどこかに出す
    const auto isKnownGroup = [](const std::string& group) {
        return group == kScene || group == kAuthoring || group == kRendering || group == kSettings || group == kDebug;
    };
    const bool hasOther = std::any_of(m_Windows.begin(), m_Windows.end(), [&](const auto& window) {
        return !isKnownGroup(window.MenuGroup);
    });
    if (hasOther && ImGui::BeginMenu("その他"))
    {
        for (const auto& window : m_Windows)
        {
            if (!isKnownGroup(window.MenuGroup))
            {
                drawItem(window);
            }
        }
        ImGui::EndMenu();
    }
}

EditorWorkspaceManager& EditorWorkspaceManager::Get()
{
    static EditorWorkspaceManager manager;
    return manager;
}

EditorWorkspaceManager::Workspace EditorWorkspaceManager::MakeWorkspace(const std::string& name,
                                                                        const std::string& preset)
{
    Workspace workspace;
    do
    {
        workspace.Id = "workspace_" + std::to_string(m_NextId++);
    } while (std::any_of(m_Workspaces.begin(), m_Workspaces.end(), [&](const auto& existing) {
        return existing.Id == workspace.Id;
    }));
    workspace.Name = name;
    workspace.Preset = preset;
    if (preset == "Shading")
    {
        workspace.VisibleWindows = {"scene", "material", "inspector", "assets", "console"};
    }
    else if (preset == "Animation")
    {
        workspace.VisibleWindows = {"scene", "hierarchy", "inspector", "animation", "sequencer"};
    }
    else if (preset == "Sequencer")
    {
        workspace.VisibleWindows = {"scene", "hierarchy", "inspector", "sequencer", "assets"};
    }
    else if (preset == "Rendering")
    {
        workspace.VisibleWindows = {"scene", "render_debug", "performance", "gbuffer", "render_settings"};
    }
    else if (preset == "Procedural")
    {
        workspace.VisibleWindows = {"procedural_studio", "procedural", "textures", "console"};
    }
    else
    {
        // UE のレベルエディターと同じ：ビューポート + 右列（アウトライナー / Details）。
        // Content Browser と Output Log はドロワー（Ctrl+Space / ステータスバー）で開く
        workspace.VisibleWindows = {"scene", "hierarchy", "inspector"};
    }
    return workspace;
}

void EditorWorkspaceManager::Initialize(bool persistent)
{
    if (m_Initialized)
    {
        return;
    }
    m_Initialized = true;
    m_Persistent = persistent;
    ImGui::GetIO().IniFilename = nullptr;
    if (persistent && Load())
    {
        ApplyActive();
        return;
    }
    for (const char* preset : {"Layout", "Shading", "Animation", "Sequencer", "Rendering", "Procedural"})
    {
        m_Workspaces.push_back(MakeWorkspace(preset, preset));
    }

    // レイアウト形式 2：UE に近い既定配置（旧形式の保存済み配置は引き継がない）
    ApplyActive();
}

std::vector<std::string> EditorWorkspaceManager::CaptureSelectedTabs() const
{
    std::vector<std::string> selected;
    ImGuiContext* context = ImGui::GetCurrentContext();
    if (!context)
    {
        return selected;
    }
    if (m_TabRestore.Active)
    {
        selected = m_TabRestore.Names;
    }
    for (ImGuiWindow* window : context->Windows)
    {
        ImGuiDockNode* node = window ? window->DockNode : nullptr;
        if (!node || !window->Active || !window->Name)
        {
            continue;
        }
        const ImGuiTabBar* tabs = node->TabBar;
        const ImGuiID pending = tabs ? tabs->NextSelectedTabId : 0;
        const auto desired = m_TabRestore.Desired.find(node->ID);
        const ImGuiID selectedId = desired != m_TabRestore.Desired.end() ? desired->second
            : pending ? pending : tabs ? tabs->SelectedTabId : node->SelectedTabId;
        if (selectedId == window->TabId || (!selectedId && node->VisibleWindow == window))
        {
            const char* stableName = std::strstr(window->Name, "###");
            selected.emplace_back(stableName ? stableName : window->Name);
        }
    }
    std::sort(selected.begin(), selected.end());
    selected.erase(std::unique(selected.begin(), selected.end()), selected.end());
    return selected;
}

void EditorWorkspaceManager::BeginTabRestore(const std::vector<std::string>& names)
{
    m_TabRestore = {};
    m_TabRestore.Active = true;
    m_TabRestore.Names = names;
    m_TabRestore.StartTime = ImGui::GetTime();
}

// ImGui のドッキングは「タブ数が増えたフレームに、最後に追加したタブ（右端）を選ぶ」。
// ワークスペース切り替え直後はウィンドウが数フレームかけて順に出てくるため、以前は 2 フレームだけ
// 選択を戻した後、遅れて出てきたウィンドウで右端のタブに切り替わっていた。
// DockSpace の直前に NextSelectedTabId を入れると、新規タブの自動選択より優先される。
void EditorWorkspaceManager::UpdateTabRestore()
{
    auto& restore = m_TabRestore;
    if (!restore.Active)
    {
        return;
    }
    // 名前 → 実際のドックノード / タブ（ウィンドウが出てきたら解決する。名前の指定を優先）
    for (auto it = restore.Names.begin(); it != restore.Names.end();)
    {
        ImGuiWindow* window = ImGui::FindWindowByName(it->c_str());
        if (window && window->DockNode && window->DockNode->TabBar &&
            ImGui::TabBarFindTabByID(window->DockNode->TabBar, window->TabId))
        {
            restore.Desired[window->DockNode->ID] = window->TabId;
            it = restore.Names.erase(it);
        }
        else
        {
            ++it;
        }
    }
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    const bool clicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) ||
                         ImGui::IsMouseClicked(ImGuiMouseButton_Middle);
    bool changed = !restore.Names.empty();
    for (auto it = restore.Desired.begin(); it != restore.Desired.end();)
    {
        ImGuiDockNode* node = ImGui::DockBuilderGetNode(it->first);
        if (!node || !node->TabBar)
        {
            changed = true; // ノードがまだ出来ていない
            ++it;
            continue;
        }
        ImGuiTabBar* tabBar = node->TabBar;
        // ユーザーがこのタブバーを押した → その選択を尊重して、以後は触らない
        if (clicked && tabBar->BarRect.Contains(mouse))
        {
            it = restore.Desired.erase(it);
            continue;
        }
        int& count = restore.TabCounts[node->ID];
        if (count != tabBar->Tabs.Size)
        {
            count = tabBar->Tabs.Size;
            changed = true;
        }
        if (ImGui::TabBarFindTabByID(tabBar, it->second))
        {
            if (tabBar->SelectedTabId != it->second)
            {
                tabBar->SelectedTabId = it->second;
                node->SelectedTabId = it->second;
                changed = true;
            }
            tabBar->NextSelectedTabId = it->second;
        }
        else
        {
            changed = true;
        }
        ++it;
    }
    restore.StableFrames = changed ? 0 : restore.StableFrames + 1;
    // タブが 30 フレーム落ち着いたら終了。出てこないウィンドウがあっても 5 秒で打ち切る
    if (restore.StableFrames >= 30 || ImGui::GetTime() - restore.StartTime > 5.0 ||
        (restore.Desired.empty() && restore.Names.empty()))
    {
        restore = {};
    }
}

void EditorWorkspaceManager::CaptureActive()
{
    auto& workspace = m_Workspaces[m_Active];
    if (workspace.MaximizedArea.empty())
    {
        workspace.SelectedTabs = CaptureSelectedTabs();
        size_t length = 0;
        const char* layout = ImGui::SaveIniSettingsToMemory(&length);
        workspace.Layout.assign(layout, length);
    }
    workspace.VisibleWindows.clear();
    workspace.AreaTypes = m_Registry.AreaTypes();
    for (const auto& window : m_Registry.Windows())
    {
        if (*window.Visible)
        {
            workspace.VisibleWindows.push_back(window.Id);
        }
    }
}

void EditorWorkspaceManager::ApplyActive()
{
    auto& workspace = m_Workspaces[m_Active];
    if (!workspace.MaximizedArea.empty() &&
        std::none_of(m_Registry.Windows().begin(), m_Registry.Windows().end(), [&](const auto& window) {
            return window.Draw && window.Id == workspace.MaximizedArea &&
                   Contains(workspace.VisibleWindows, window.Id);
        }))
    {
        workspace.MaximizedArea.clear();
    }
    ImGui::FocusWindow(nullptr);
    m_Registry.RestoreAreaTypes(workspace.AreaTypes);
    ImGui::ClearIniSettings();
    if (!workspace.Layout.empty())
    {
        // Migrate legacy display-name keys to stable area identities without changing their DockId/geometry.
        std::string layout = workspace.Layout;
        for (const auto& window : m_Registry.Windows())
        {
            if (!window.Draw)
            {
                continue;
            }
            const auto oldHeader = "[Window][" + window.DockTitle + "]";
            const auto newHeader = "[Window][###EditorArea_" + window.Id + "]";
            const auto position = layout.find(oldHeader);
            if (position != std::string::npos)
            {
                layout.replace(position, oldHeader.size(), newHeader);
            }
        }
        const std::string oldMaterial = "[Window][###MaterialAssetEditor]";
        const auto materialPosition = layout.find(oldMaterial);
        if (materialPosition != std::string::npos)
        {
            layout.replace(materialPosition, oldMaterial.size(), "[Window][###EditorArea_material]");
        }
        ImGui::LoadIniSettingsFromMemory(layout.data(), layout.size());
    }
    for (const auto& window : m_Registry.Windows())
    {
        *window.Visible = Contains(workspace.VisibleWindows, window.Id);
    }
    m_BuildLayout = workspace.Layout.empty();
    m_RestoreDockTabs = !m_BuildLayout;
    // 最後に見ていたタブ（ウィンドウ名）を、ウィンドウが出揃うまで維持する
    BeginTabRestore(workspace.SelectedTabs);
}

void EditorWorkspaceManager::Queue(Action action, const std::string& id)
{
    m_Action = action;
    m_ActionId = id;
}

void EditorWorkspaceManager::BeginFrame()
{
    m_Registry.ApplyPendingTypes();
    if (!m_Initialized || m_Action == Action::None)
    {
        return;
    }
    CaptureActive();
    if (m_Action == Action::Maximize)
    {
        auto& workspace = m_Workspaces[m_Active];
        if (workspace.MaximizedArea.empty())
        {
            workspace.MaximizedArea = m_ActionId;
        }
        else
        {
            workspace.MaximizedArea.clear();
            ApplyActive();
        }
        m_Action = Action::None;
        m_ActionId.clear();
        m_ForceSave = true;
        return;
    }
    const auto found = std::find_if(m_Workspaces.begin(), m_Workspaces.end(), [&](const auto& workspace) {
        return workspace.Id == m_ActionId;
    });
    const size_t target = static_cast<size_t>(found - m_Workspaces.begin());
    const std::string activeId = m_Workspaces[m_Active].Id;
    bool apply = false;
    if (m_Action == Action::Add && m_Workspaces.size() < MaxWorkspaces)
    {
        m_Workspaces.push_back(MakeWorkspace("Workspace", "Layout"));
        m_Active = m_Workspaces.size() - 1;
        apply = true;
    }
    else if (target < m_Workspaces.size())
    {
        switch (m_Action)
        {
            case Action::Switch:
                apply = target != m_Active;
                m_Active = target;
                break;
            case Action::Duplicate:
                if (m_Workspaces.size() < MaxWorkspaces)
                {
                    Workspace copy = m_Workspaces[target];
                    copy.Id = MakeWorkspace(copy.Name, copy.Preset).Id;
                    copy.Name += " Copy";
                    m_Workspaces.insert(m_Workspaces.begin() + target + 1, std::move(copy));
                    m_Active = target + 1;
                    apply = true;
                }
                break;
            case Action::Delete:
                if (m_Workspaces.size() > 1)
                {
                    const bool deletedActive = target == m_Active;
                    m_Workspaces.erase(m_Workspaces.begin() + target);
                    if (deletedActive)
                    {
                        m_Active = (std::min)(target, m_Workspaces.size() - 1);
                        apply = true;
                    }
                    else if (target < m_Active)
                    {
                        --m_Active;
                    }
                }
                break;
            case Action::MoveLeft:
            case Action::MoveRight: {
                const size_t other = m_Action == Action::MoveLeft ? (target == 0 ? 0 : target - 1)
                                                                  : (std::min)(target + 1, m_Workspaces.size() - 1);
                std::swap(m_Workspaces[target], m_Workspaces[other]);
                for (size_t i = 0; i < m_Workspaces.size(); ++i)
                {
                    if (m_Workspaces[i].Id == activeId)
                    {
                        m_Active = i;
                    }
                }
                break;
            }
            case Action::SaveLayout: {
                // CaptureActive 済み（BeginFrame の先頭）なので、アクティブの現在の配置がそのまま入っている
                auto& workspace = m_Workspaces[target];
                workspace.SavedLayout = workspace.Layout;
                workspace.SavedVisibleWindows = workspace.VisibleWindows;
                workspace.SavedAreaTypes = workspace.AreaTypes;
                m_ForceSave = true;
                break;
            }
            case Action::RestoreSaved: {
                auto& workspace = m_Workspaces[target];
                if (!workspace.SavedLayout.empty())
                {
                    workspace.Layout = workspace.SavedLayout;
                    workspace.VisibleWindows = workspace.SavedVisibleWindows;
                    workspace.AreaTypes = workspace.SavedAreaTypes;
                    workspace.MaximizedArea.clear();
                    apply = target == m_Active;
                }
                break;
            }
            case Action::Reset: {
                const auto preset = MakeWorkspace(m_Workspaces[target].Name, m_Workspaces[target].Preset);
                m_Workspaces[target].VisibleWindows = preset.VisibleWindows;
                m_Workspaces[target].AreaTypes.clear();
                m_Workspaces[target].Layout.clear();
                m_Workspaces[target].SelectedTabs.clear();
                m_Workspaces[target].MaximizedArea.clear();
                apply = target == m_Active;
                break;
            }
            default:
                break;
        }
    }
    m_Action = Action::None;
    m_ActionId.clear();
    if (apply)
    {
        ApplyActive();
    }
    Save();
}

void EditorWorkspaceManager::DrawTabBar()
{
    if (!m_Initialized || m_Workspaces.empty())
    {
        return;
    }
    // ツールバーと同じくビューポートの作業領域から差し引くので、ドックスペースはこの下から始まる
    const float uiScale = EditorPreferences::Get().UiScale;
    ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float padding = 3.0f * uiScale;
    const float height = ImGui::GetFrameHeight() + padding * 2.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8.0f * uiScale, padding));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, EditorPreferences::PanelDark());
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavFocus;
    const bool open = ImGui::BeginViewportSideBar("##EditorWorkspaceBar", viewport, ImGuiDir_Up, height, flags);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    if (open)
    {
        DrawTabs(0.0f);
        // ドック領域との境界線
        const ImVec2 min = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(min.x, min.y + size.y - 1.0f), ImVec2(min.x + size.x, min.y + size.y - 1.0f),
                                            ImGui::GetColorU32(ImGuiCol_Border));
    }
    ImGui::End();
}

void EditorWorkspaceManager::DrawTabs(float reserveRight)
{
    // メインメニューバー内（ヘルプの右隣）でも、通常のウィンドウ内でも使える。
    // メニューバー内ではメニュー項目と同じ高さ・同じ縦位置に揃える。
    const bool inMenuBar = ImGui::GetCurrentWindow()->DC.MenuBarAppending;
    const float tabHeight = inMenuBar ? ImGui::GetTextLineHeight() : ImGui::GetFrameHeight();
    const float uiScale = EditorPreferences::Get().UiScale;
    const ImVec4 accent = EditorPreferences::Accent();
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2.0f * uiScale, ImGui::GetStyle().ItemSpacing.y));
    ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.5f, 0.5f));
    size_t overflowFrom = m_Workspaces.size();
    for (size_t i = 0; i < m_Workspaces.size(); ++i)
    {
        auto& workspace = m_Workspaces[i];
        const float width = ImGui::CalcTextSize(workspace.Name.c_str()).x + 22.0f * uiScale;
        if (i != 0)
        {
            ImGui::SameLine();
        }
        if (i != 0 && ImGui::GetContentRegionAvail().x - width < reserveRight + ImGui::GetFrameHeight())
        {
            overflowFrom = i;
            break;
        }
        ImGui::PushID(workspace.Id.c_str());
        const bool active = i == m_Active;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Header, ImGui::GetStyleColorVec4(ImGuiCol_WindowBg));
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 1.0f, 1.0f, 1.0f));
        }
        if (ImGui::Selectable((workspace.Name + "###WorkspaceTab").c_str(), active, 0, ImVec2(width, tabHeight)))
        {
            Queue(Action::Switch, workspace.Id);
        }
        if (active)
        {
            ImGui::PopStyleColor(2);
            // 下線はバー（メニューバー / 専用バー）の下端に合わせる
            ImGui::GetWindowDrawList()->AddRectFilled(
                ImVec2(start.x, start.y + ImGui::GetFrameHeight() - 2.0f * uiScale),
                ImVec2(start.x + width, start.y + ImGui::GetFrameHeight()), ImGui::GetColorU32(accent));
        }
        ImGui::SetItemTooltip("ワークスペース: %s\n右クリック: 名前変更 / 複製 / 移動 / レイアウトの保存・復元 / 削除",
                              workspace.Name.c_str());
        if (ImGui::BeginPopupContextItem("WorkspaceMenu"))
        {
            if (ImGui::IsWindowAppearing())
            {
                snprintf(m_Rename, sizeof(m_Rename), "%s", workspace.Name.c_str());
            }
            ImGui::SeparatorText("ワークスペース");
            ImGui::SetNextItemWidth(220.0f);
            if (ImGui::InputText("名前", m_Rename, sizeof(m_Rename), ImGuiInputTextFlags_EnterReturnsTrue) &&
                m_Rename[0] != '\0')
            {
                workspace.Name = m_Rename;
                m_ForceSave = true;
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem("複製", nullptr, false, m_Workspaces.size() < MaxWorkspaces))
            {
                Queue(Action::Duplicate, workspace.Id);
            }
            if (ImGui::MenuItem("左へ移動", nullptr, false, i > 0))
            {
                Queue(Action::MoveLeft, workspace.Id);
            }
            if (ImGui::MenuItem("右へ移動", nullptr, false, i + 1 < m_Workspaces.size()))
            {
                Queue(Action::MoveRight, workspace.Id);
            }
            ImGui::Separator();
            // #15 レイアウトの保存 / 復元（Workspace ごと）
            if (ImGui::MenuItem("現在のレイアウトを保存", nullptr, false, i == m_Active))
            {
                Queue(Action::SaveLayout, workspace.Id);
            }
            ImGui::SetItemTooltip("パネルの配置・表示・エディタータイプを、この Workspace の保存レイアウトとして記録します");
            if (ImGui::MenuItem("保存したレイアウトに戻す", nullptr, false, !workspace.SavedLayout.empty()))
            {
                Queue(Action::RestoreSaved, workspace.Id);
            }
            if (ImGui::MenuItem("初期レイアウトに戻す"))
            {
                Queue(Action::Reset, workspace.Id);
            }
            if (ImGui::MenuItem("ワークスペースを削除", nullptr, false, m_Workspaces.size() > 1))
            {
                Queue(Action::Delete, workspace.Id);
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (overflowFrom < m_Workspaces.size())
    {
        // 入りきらない Workspace はドロップダウンにまとめる
        if (ImGui::BeginMenu("»##WorkspaceOverflow"))
        {
            for (size_t i = overflowFrom; i < m_Workspaces.size(); ++i)
            {
                if (ImGui::MenuItem(m_Workspaces[i].Name.c_str(), nullptr, i == m_Active))
                {
                    Queue(Action::Switch, m_Workspaces[i].Id);
                }
            }
            ImGui::EndMenu();
        }
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(m_Workspaces.size() >= MaxWorkspaces);
    if (ImGui::Selectable("+##AddWorkspace", false, 0, ImVec2(ImGui::GetFrameHeight(), tabHeight)))
    {
        Queue(Action::Add, {});
    }
    ImGui::SetItemTooltip("ワークスペースを追加");
    ImGui::EndDisabled();
    ImGui::PopStyleVar(2);
    if (!m_SaveError.empty())
    {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1, 0.55f, 0.25f, 1), "レイアウト保存エラー");
        ImGui::SetItemTooltip("%s", m_SaveError.c_str());
    }
}

void EditorWorkspaceManager::RequestSwitch(size_t index)
{
    if (m_Initialized && index < m_Workspaces.size())
    {
        Queue(Action::Switch, m_Workspaces[index].Id);
    }
}

uint64_t EditorWorkspaceManager::VisibilitySignature() const
{
    // FNV-1a。表示中のウィンドウとエリアタイプの組み合わせが変わったかだけを検出する
    uint64_t hash = 1469598103934665603ull;
    auto mix = [&hash](const std::string& text) {
        for (unsigned char c : text)
        {
            hash = (hash ^ c) * 1099511628211ull;
        }
        hash = (hash ^ 0xFFu) * 1099511628211ull;
    };
    for (const auto& window : m_Registry.Windows())
    {
        if (*window.Visible)
        {
            mix(window.Id);
        }
    }
    for (const auto& [area, type] : m_Registry.AreaTypes())
    {
        mix(area);
        mix(type);
    }
    mix(std::to_string(m_Active));
    // タブを切り替えただけでも保存する（次回起動でも最後のタブに戻す）
    for (const auto& name : CaptureSelectedTabs())
    {
        mix(name);
    }
    return hash;
}

ImGuiID EditorWorkspaceManager::DockspaceId() const
{
    // Same runtime IDs are safe: switches clear and restore the entire settings snapshot.
    // Retaining the original root also permits importing editor_layout.cfg without data loss.
    return ImGui::GetID("MainEditorDockSpace");
}

void EditorWorkspaceManager::DrawDockSpace()
{
    m_AreaWorkPosition = ImGui::GetCursorScreenPos();
    m_AreaWorkSize = ImGui::GetContentRegionAvail();
    const ImGuiID root = DockspaceId();
    if (m_BuildLayout || !ImGui::DockBuilderGetNode(root))
    {
        ImGui::DockBuilderRemoveNode(root);
        ImGui::DockBuilderAddNode(root, ImGuiDockNodeFlags_DockSpace);
        ImGui::DockBuilderSetNodeSize(root, ImGui::GetContentRegionAvail());
        ImGuiID center = root;
        const auto& preset = m_Workspaces[m_Active].Preset;
        const bool levelEditor = preset == "Layout";
        // UE 配置：右列を 24% にして上下（アウトライナー 40% / Details 60%）。下段・左列は使うときだけ
        ImGuiID right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, levelEditor ? 0.24f : 0.30f, nullptr, &center);
        const ImGuiID bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, 0.27f, nullptr, &center);
        ImGuiID left = levelEditor ? 0 : ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, 0.20f, nullptr, &center);
        ImGuiID rightTop = right;
        if (levelEditor)
        {
            rightTop = ImGui::DockBuilderSplitNode(right, ImGuiDir_Up, 0.40f, nullptr, &right);
            left = rightTop;
        }
        for (const auto& window : m_Registry.Windows())
        {
            if (!*window.Visible || window.DockTitle.empty())
            {
                continue;
            }
            ImGuiID node = right;
            if (window.Id == "scene" || (preset == "Shading" && window.Id == "material") ||
                (preset == "Procedural" && window.Id == "procedural_studio"))
            {
                node = center;
            }
            else if (window.Id == "hierarchy" || window.Id == "render_debug" || window.Id == "textures" ||
                     window.Id == "changes")
            {
                node = left;
            }
            else if (window.Id == "assets" || window.Id == "console" || window.Id == "sequencer" ||
                     window.Id == "performance")
            {
                node = bottom;
            }
            if (preset == "Shading" && window.Id == "scene")
            {
                node = left;
            }
            const auto title = window.Draw ? m_Registry.AreaTitle(window) : window.DockTitle;
            ImGui::DockBuilderDockWindow(title.c_str(), node);
        }
        ImGui::DockBuilderFinish(root);
        m_BuildLayout = false;
    }
    if (m_RestoreDockTabs)
    {
        const auto capture = [&](const auto& visit, const ImGuiDockNode* node) -> void {
            if (!node)
            {
                return;
            }
            if (node->SelectedTabId)
            {
                m_TabRestore.Desired.try_emplace(node->ID, node->SelectedTabId);
            }
            visit(visit, node->ChildNodes[0]);
            visit(visit, node->ChildNodes[1]);
        };
        capture(capture, ImGui::DockBuilderGetNode(root));
        m_RestoreDockTabs = false;
    }
    UpdateTabRestore();
    ImGui::DockSpace(root, ImVec2(0, 0));
}

void EditorWorkspaceManager::RequestReset()
{
    if (m_Initialized)
    {
        Queue(Action::Reset, m_Workspaces[m_Active].Id);
    }
}

void EditorWorkspaceManager::RequestMaximize(const std::string& area)
{
    Queue(Action::Maximize, area);
}

bool EditorWorkspaceManager::IsAreaDrawn(const std::string& area) const
{
    return m_Workspaces.empty() || m_Workspaces[m_Active].MaximizedArea.empty() || IsMaximized(area);
}

bool EditorWorkspaceManager::IsMaximized(const std::string& area) const
{
    return !m_Workspaces.empty() && m_Workspaces[m_Active].MaximizedArea == area;
}

bool EditorWorkspaceManager::Load()
{
    constexpr int kLayoutVersion = 2;
    std::ifstream input(WorkspacePath, std::ios::binary);
    if (!input)
    {
        return false;
    }
    std::error_code error;
    if (std::filesystem::file_size(WorkspacePath, error) > 32 * 1024 * 1024 || error)
    {
        return false;
    }
    Json::Value document;
    Json::CharReaderBuilder reader;
    std::string parseError;
    if (!Json::parseFromStream(reader, input, &document, &parseError) || !document.isObject() ||
        !document["version"].isInt() || document["version"].asInt() != kLayoutVersion || !document["active"].isString() ||
        !document["workspaces"].isArray() || document["workspaces"].empty() ||
        document["workspaces"].size() > MaxWorkspaces)
    {
        return false;
    }
    std::vector<Workspace> loaded;
    std::unordered_set<std::string> ids;
    for (const auto& value : document["workspaces"])
    {
        if (!value.isObject() || !value["id"].isString() || !value["name"].isString() || !value["preset"].isString() ||
            !value["layout"].isString() || !value["visible"].isArray())
        {
            return false;
        }
        Workspace workspace;
        workspace.Id = value["id"].asString();
        workspace.Name = value["name"].asString();
        workspace.Preset = value["preset"].asString();
        workspace.Layout = value["layout"].asString();
        if (value["maximized"].isString())
        {
            workspace.MaximizedArea = value["maximized"].asString();
        }
        if (value["selected_tabs"].isArray())
        {
            for (const auto& name : value["selected_tabs"])
            {
                if (name.isString() && !name.asString().empty())
                {
                    workspace.SelectedTabs.push_back(name.asString());
                }
            }
        }
        if (value["saved"].isObject())
        {
            const auto& saved = value["saved"];
            workspace.SavedLayout = saved.get("layout", "").asString();
            for (const auto& visible : saved["visible"])
            {
                if (visible.isString())
                {
                    workspace.SavedVisibleWindows.push_back(visible.asString());
                }
            }
            if (saved["types"].isObject())
            {
                for (const auto& area : saved["types"].getMemberNames())
                {
                    if (saved["types"][area].isString())
                    {
                        workspace.SavedAreaTypes[area] = saved["types"][area].asString();
                    }
                }
            }
        }
        if (value["types"].isObject())
        {
            for (const auto& area : value["types"].getMemberNames())
            {
                if (value["types"][area].isString())
                {
                    workspace.AreaTypes[area] = value["types"][area].asString();
                }
            }
        }
        if (workspace.Id.empty() || workspace.Name.empty() || !ids.insert(workspace.Id).second)
        {
            return false;
        }
        for (const auto& visible : value["visible"])
        {
            if (visible.isString())
            {
                workspace.VisibleWindows.push_back(visible.asString());
            }
        }
        loaded.push_back(std::move(workspace));
    }
    m_Workspaces = std::move(loaded);
    // Never trust a persisted counter to keep IDs unique after hand editing or old versions.
    m_NextId = 1;
    while (ids.contains("workspace_" + std::to_string(m_NextId)))
    {
        ++m_NextId;
    }
    const auto active = document.get("active", "").asString();
    for (size_t i = 0; i < m_Workspaces.size(); ++i)
    {
        if (m_Workspaces[i].Id == active)
        {
            m_Active = i;
        }
    }
    return true;
}

void EditorWorkspaceManager::Save()
{
    if (!m_Persistent || !m_Initialized)
    {
        return;
    }
    Json::Value document(Json::objectValue);
    constexpr int kLayoutVersion = 2;
    document["version"] = kLayoutVersion;
    document["active"] = m_Workspaces[m_Active].Id;
    document["workspaces"] = Json::Value(Json::arrayValue);
    for (const auto& workspace : m_Workspaces)
    {
        Json::Value value(Json::objectValue);
        value["id"] = workspace.Id;
        value["name"] = workspace.Name;
        value["preset"] = workspace.Preset;
        value["layout"] = workspace.Layout;
        value["maximized"] = workspace.MaximizedArea;
        value["selected_tabs"] = Json::Value(Json::arrayValue);
        for (const auto& name : workspace.SelectedTabs)
        {
            value["selected_tabs"].append(name);
        }
        value["visible"] = Json::Value(Json::arrayValue);
        value["types"] = Json::Value(Json::objectValue);
        for (const auto& [area, type] : workspace.AreaTypes)
        {
            value["types"][area] = type;
        }
        for (const auto& id : workspace.VisibleWindows)
        {
            value["visible"].append(id);
        }
        if (!workspace.SavedLayout.empty())
        {
            Json::Value saved(Json::objectValue);
            saved["layout"] = workspace.SavedLayout;
            saved["visible"] = Json::Value(Json::arrayValue);
            for (const auto& id : workspace.SavedVisibleWindows)
            {
                saved["visible"].append(id);
            }
            saved["types"] = Json::Value(Json::objectValue);
            for (const auto& [area, type] : workspace.SavedAreaTypes)
            {
                saved["types"][area] = type;
            }
            value["saved"] = std::move(saved);
        }
        document["workspaces"].append(std::move(value));
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    const std::string contents = Json::writeString(writer, document);
    if (contents == m_LastSaved)
    {
        return;
    }
    std::error_code directoryError;
    std::filesystem::create_directories("Save", directoryError);
    if (directoryError)
    {
        m_SaveError = directoryError.message();
        return;
    }
    if (WriteAssetFile(WorkspacePath, contents, m_SaveError))
    {
        m_LastSaved = contents;
        m_SaveError.clear();
    }
}

void EditorWorkspaceManager::AutoSave()
{
    if (!m_Initialized || ImGui::GetTime() < m_NextSave || ImGui::IsAnyItemActive() ||
        ImGui::IsMouseDown(ImGuiMouseButton_Left))
    {
        return;
    }
    m_NextSave = ImGui::GetTime() + 2.0;
    // 最適化：ドッキング配置（ImGui の ini）も表示ウィンドウも変わっていなければ、
    // 2 秒ごとの SaveIniSettingsToMemory と JSON 生成を丸ごと省く。
    ImGuiIO& io = ImGui::GetIO();
    const uint64_t signature = VisibilitySignature();
    if (!m_ForceSave && !io.WantSaveIniSettings && signature == m_LastVisibilitySignature)
    {
        return;
    }
    io.WantSaveIniSettings = false;
    m_LastVisibilitySignature = signature;
    m_ForceSave = false;
    CaptureActive();
    Save();
}

void EditorWorkspaceManager::Shutdown()
{
    if (!m_Initialized)
    {
        return;
    }
    CaptureActive();
    Save();
    m_Workspaces.clear();
    m_Registry = {};
    m_Initialized = false;
    m_Active = 0;
    m_Action = Action::None;
    m_RestoreDockTabs = false;
    m_TabRestore = {};
    m_LastSaved.clear();
}

