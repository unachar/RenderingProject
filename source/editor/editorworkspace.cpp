#include "pch.h"
#include "editorworkspace.h"
#include "materialasset.h"
#include "editorpreferences.h"
#include "niagarawindow.h"
#include "editorshell.h"
#include "editoricons.h"
#include <imgui_internal.h>
#include <json/json.h>
#include <fstream>
#include <sstream>
#include <unordered_set>

namespace
{
    constexpr const char* WorkspacePath = "Save/editor_workspaces.json";
    constexpr const char* LayoutLibraryPath = "Save/editor_layouts.json";
    constexpr size_t MaxWorkspaces = 64;
    constexpr size_t MaxUserLayouts = 64;
    constexpr size_t MaxLayoutNameBytes = 60;
    // 既定の配置の改訂番号。上げると、"Layout" ワークスペースの配置を新しい既定へ移行する（旧配置はライブラリへ退避）
    //  3: 既定を「スタジオ」（左アウトライナー / 右インスペクター / 下コンテンツ・ログ）に変更
    //  4: 作業別の 11 ワークスペースにした。既存のワークスペースと配置は変えず、足りないものだけを追加する
    constexpr int kDefaultLayoutRevision = 4;
    constexpr const char* kPresetKeyPrefix = "preset:";
    constexpr const char* kUserKeyPrefix = "user:";
    constexpr const char* kLayoutPopupId = "##LayoutMenuPopup";

    bool Contains(const std::vector<std::string>& values, const std::string& value)
    {
        return std::find(values.begin(), values.end(), value) != values.end();
    }

    // ------------------------------------------------------------------ 組み込みレイアウト（プリセット）
    // ドックの区画。左右の列は上下 2 段に分けられる。下段は中央列（ビューポートの下）だけに置き、左右の列は縦いっぱいに使う
    enum class DockSlot
    {
        Center,
        Left,
        LeftBottom,
        Right,
        RightBottom,
        Bottom
    };

    struct PresetWindow
    {
        const char* Id;
        DockSlot Slot;
    };

    struct LayoutPreset
    {
        const char* Id;      // 保存キー（変更しない）
        const char* Name;    // ボタン・一覧の表示名
        const char* Summary; // 一覧の 2 行目
        const char* Category;
        float LeftWidth;     // 画面幅に対する左列の割合
        float RightWidth;    // 画面幅に対する右列の割合
        float BottomHeight;  // 中央列の高さに対する下段の割合
        float LeftTopRatio;  // 左列を上下に分けるときの上段の割合
        float RightTopRatio; // 右列を上下に分けるときの上段の割合
        std::vector<PresetWindow> Windows; // 同じ区画のウィンドウはタブになり、先頭のタブを前面にする
    };

    constexpr const char* kGeneralCategory = "汎用";
    constexpr const char* kPurposeCategory = "用途別";
    constexpr const char* kDefaultPresetId = "studio";

    const std::vector<LayoutPreset>& LayoutPresets()
    {
        using enum DockSlot;
        static const std::vector<LayoutPreset> presets = {
            {"studio", "スタジオ", "標準。左に一覧、右に詳細、下にコンテンツとログ", kGeneralCategory, 0.17f, 0.23f, 0.28f,
             0.5f, 0.5f,
             {{"scene", Center}, {"hierarchy", Left}, {"inspector", Right}, {"assets", Bottom}, {"console", Bottom}}},
            {"focus", "フォーカス", "ビューポート最大。コンテンツは Ctrl+Space で呼ぶ", kGeneralCategory, 0.0f, 0.24f, 0.0f,
             0.5f, 0.40f, {{"scene", Center}, {"hierarchy", Right}, {"inspector", RightBottom}}},
            {"wide", "ワイド", "大画面向け。左右の列を上下 2 段に使う", kGeneralCategory, 0.18f, 0.24f, 0.22f, 0.55f, 0.62f,
             {{"scene", Center},
              {"hierarchy", Left},
              {"assets", LeftBottom},
              {"inspector", Right},
              {"render_settings", RightBottom},
              {"console", Bottom}}},
            {"modeling", "モデリング", "広いビューポートと、形状・配置の詳細", kPurposeCategory, 0.17f, 0.24f, 0.24f, 0.5f, 0.5f,
             {{"scene", Center}, {"hierarchy", Left}, {"inspector", Right}, {"history", RightBottom}, {"assets", Bottom}}},
            {"geometry", "ジオメトリノード", "上に結果、下にノード。右で値を調整", kPurposeCategory, 0.0f, 0.22f, 0.56f, 0.5f, 0.42f,
             {{"scene", Center}, {"hierarchy", Right}, {"inspector", RightBottom}, {"geometry_nodes", Bottom}, {"assets", Bottom}}},
            {"shading", "マテリアル", "マテリアルグラフとビューポートを並べる", kPurposeCategory, 0.32f, 0.22f, 0.26f, 0.5f, 0.5f,
             {{"material", Center}, {"scene", Left}, {"inspector", Right}, {"assets", Bottom}, {"textures", Bottom}, {"console", Bottom}}},
            {"lighting", "ライティング", "ライトの一覧と、影・反射・露光の設定", kPurposeCategory, 0.18f, 0.25f, 0.0f, 0.5f, 0.5f,
             {{"scene", Center}, {"hierarchy", Left}, {"inspector", Right}, {"raytracing", RightBottom}, {"render_settings", RightBottom}}},
            {"world", "ワールド", "空・雲・大気・天候を、風景を見ながら調整", kPurposeCategory, 0.0f, 0.27f, 0.0f, 0.5f, 0.55f,
             {{"scene", Center}, {"atmosphere", Right}, {"clouds", RightBottom}, {"science_settings", RightBottom}}},
            {"terrain", "地形・惑星", "地形と惑星の生成設定", kPurposeCategory, 0.17f, 0.27f, 0.30f, 0.5f, 0.55f,
             {{"scene", Center}, {"hierarchy", Left}, {"procedural", Right}, {"inspector", RightBottom}, {"geometry_nodes", Bottom}, {"procedural_studio", Bottom}}},
            {"animation", "アニメーション", "プレビューとタイムラインを同時に見る", kPurposeCategory, 0.17f, 0.24f, 0.32f,
             0.5f, 0.5f,
             {{"scene", Center},
              {"hierarchy", Left},
              {"inspector", Right},
              {"animation", RightBottom},
              {"sequencer", Bottom}}},
            {"vfx", "VFX", "パーティクルのグラフと、シーンでの見え方", kPurposeCategory, 0.36f, 0.0f, 0.22f, 0.62f, 0.5f,
             {{"niagara", Center}, {"scene", Left}, {"inspector", LeftBottom}, {"assets", Bottom}, {"console", Bottom}}},
            {"rendering", "レンダリング", "画質の設定と、バッファーの確認", kPurposeCategory, 0.0f, 0.27f, 0.28f, 0.5f, 0.6f,
             {{"scene", Center}, {"render_settings", Right}, {"project_settings", Right}, {"raytracing", RightBottom}, {"gbuffer", Bottom}, {"render_debug", Bottom}}},
            {"profiling", "プロファイリング", "時間・メモリ・Render Graph を並べて原因を探す", kPurposeCategory, 0.34f, 0.0f, 0.46f, 0.62f, 0.5f,
             {{"profiler", Center}, {"scene", Left}, {"performance", LeftBottom}, {"render_graph", Bottom}, {"gpu_driven", Bottom}, {"virtual_geometry", Bottom}, {"asset_streaming", Bottom}}},
            {"sequencer", "シーケンサー", "カット編集向けの広いタイムライン", kPurposeCategory, 0.17f, 0.23f, 0.36f, 0.5f,
             0.5f,
             {{"scene", Center}, {"hierarchy", Left}, {"inspector", Right}, {"sequencer", Bottom}, {"assets", Bottom}}},
            {"procedural", "プロシージャル", "生成グラフとパラメーター", kPurposeCategory, 0.20f, 0.26f, 0.24f, 0.5f, 0.5f,
             {{"procedural_studio", Center}, {"textures", Left}, {"procedural", Right}, {"console", Bottom}}},
        };
        return presets;
    }

    const LayoutPreset* FindPreset(const std::string& id)
    {
        for (const auto& preset : LayoutPresets())
        {
            if (id == preset.Id)
            {
                return &preset;
            }
        }
        return nullptr;
    }

    // 作業の順に並べる。Preset は保存キー（変更しない。Shading などは以前の版から使っている名前）
    struct WorkspaceKind
    {
        const char* Preset;
        const char* Name;
        const char* Layout;
        const char* OldName; // 以前の版の既定名。利用者が変えていなければ、新しい名前に置き換える
    };
    constexpr WorkspaceKind kWorkspaceKinds[] = {
        {"Layout", "シーン", "studio", "Layout"},
        {"Modeling", "モデリング", "modeling", nullptr},
        {"Geometry", "ジオメトリノード", "geometry", nullptr},
        {"Shading", "マテリアル", "shading", "Shading"},
        {"Lighting", "ライティング", "lighting", nullptr},
        {"World", "ワールド", "world", nullptr},
        {"Terrain", "地形・惑星", "terrain", nullptr},
        {"Animation", "アニメーション", "animation", "Animation"},
        {"Vfx", "VFX", "vfx", nullptr},
        {"Rendering", "レンダリング", "rendering", "Rendering"},
        {"Profiling", "プロファイリング", "profiling", nullptr},
        // 以前の版で作られたもの。新しくは作らない
        {"Sequencer", "シーケンサー", "sequencer", "Sequencer"},
        {"Procedural", "プロシージャル", "procedural", "Procedural"},
    };
    constexpr size_t kStandardWorkspaces = 11;

    const char* DefaultPresetFor(const std::string& workspacePreset)
    {
        for (const auto& kind : kWorkspaceKinds)
        {
            if (workspacePreset == kind.Preset)
            {
                return kind.Layout;
            }
        }
        return kDefaultPresetId;
    }

    bool PresetUsesSlot(const LayoutPreset& preset, DockSlot slot)
    {
        return std::any_of(preset.Windows.begin(), preset.Windows.end(), [&](const PresetWindow& window) {
            return window.Slot == slot;
        });
    }

    std::vector<std::string> PresetWindowIds(const LayoutPreset& preset)
    {
        std::vector<std::string> ids;
        for (const auto& window : preset.Windows)
        {
            ids.emplace_back(window.Id);
        }
        return ids;
    }

    // 補助文字の色を薄めて塗りに使う
    ImU32 DimColorU32(float alpha)
    {
        ImVec4 color = EditorPreferences::TextDim();
        color.w *= alpha;
        return ImGui::GetColorU32(color);
    }

    // 区画の矩形（サムネイル用）。ドックの組み立てと同じ規則で、プリセットの割合から計算する
    struct SlotRects
    {
        ImRect Center, Left, LeftBottom, Right, RightBottom, Bottom;
        bool HasLeft = false, HasLeftBottom = false, HasRight = false, HasRightBottom = false, HasBottom = false;
    };

    SlotRects ComputeSlotRects(const LayoutPreset& preset, const ImRect& area)
    {
        SlotRects rects;
        const bool usesLeft = PresetUsesSlot(preset, DockSlot::Left);
        const bool usesLeftBottom = PresetUsesSlot(preset, DockSlot::LeftBottom);
        const bool usesRight = PresetUsesSlot(preset, DockSlot::Right);
        const bool usesRightBottom = PresetUsesSlot(preset, DockSlot::RightBottom);
        rects.HasLeft = preset.LeftWidth > 0.0f && (usesLeft || usesLeftBottom);
        rects.HasRight = preset.RightWidth > 0.0f && (usesRight || usesRightBottom);
        rects.HasBottom = preset.BottomHeight > 0.0f && PresetUsesSlot(preset, DockSlot::Bottom);
        rects.HasLeftBottom = rects.HasLeft && usesLeft && usesLeftBottom;
        rects.HasRightBottom = rects.HasRight && usesRight && usesRightBottom;

        const float width = area.GetWidth();
        const float height = area.GetHeight();
        const float leftEdge = rects.HasLeft ? area.Min.x + width * preset.LeftWidth : area.Min.x;
        const float rightEdge = rects.HasRight ? area.Max.x - width * preset.RightWidth : area.Max.x;
        const float bottomEdge = rects.HasBottom ? area.Max.y - height * preset.BottomHeight : area.Max.y;
        const float leftSplit = area.Min.y + height * preset.LeftTopRatio;
        const float rightSplit = area.Min.y + height * preset.RightTopRatio;

        rects.Left = ImRect(area.Min, ImVec2(leftEdge, rects.HasLeftBottom ? leftSplit : area.Max.y));
        rects.LeftBottom = ImRect(ImVec2(area.Min.x, leftSplit), ImVec2(leftEdge, area.Max.y));
        rects.Right = ImRect(ImVec2(rightEdge, area.Min.y), ImVec2(area.Max.x, rects.HasRightBottom ? rightSplit : area.Max.y));
        rects.RightBottom = ImRect(ImVec2(rightEdge, rightSplit), area.Max);
        rects.Center = ImRect(ImVec2(leftEdge, area.Min.y), ImVec2(rightEdge, bottomEdge));
        rects.Bottom = ImRect(ImVec2(leftEdge, bottomEdge), ImVec2(rightEdge, area.Max.y));
        return rects;
    }

    // 一覧の左に出す配置図。中央（主役のパネル）はアクセント色、それ以外は控えめに塗る
    void DrawPresetThumbnail(ImDrawList* draw, const ImRect& area, const LayoutPreset& preset, bool current)
    {
        const float scale = EditorPreferences::Get().UiScale;
        const float gap = (std::max)(1.0f, ImFloor(1.5f * scale));
        const float rounding = 2.0f * scale;
        const SlotRects rects = ComputeSlotRects(preset, area);
        const ImU32 panelColor = DimColorU32(current ? 0.45f : 0.30f);
        const ImU32 centerColor = EditorPreferences::AccentU32(current ? 0.95f : 0.60f);
        auto fill = [&](const ImRect& rect, ImU32 color) {
            const ImVec2 min(rect.Min.x + gap * 0.5f, rect.Min.y + gap * 0.5f);
            const ImVec2 max(rect.Max.x - gap * 0.5f, rect.Max.y - gap * 0.5f);
            if (max.x > min.x && max.y > min.y)
            {
                draw->AddRectFilled(min, max, color, rounding);
            }
        };
        fill(rects.Center, centerColor);
        if (rects.HasLeft)
        {
            fill(rects.Left, panelColor);
            if (rects.HasLeftBottom)
            {
                fill(rects.LeftBottom, panelColor);
            }
        }
        if (rects.HasRight)
        {
            fill(rects.Right, panelColor);
            if (rects.HasRightBottom)
            {
                fill(rects.RightBottom, panelColor);
            }
        }
        if (rects.HasBottom)
        {
            fill(rects.Bottom, panelColor);
        }
    }

    // ユーザーが保存したレイアウトの印（配置は ini でしか持たないので、図ではなく記号で示す）
    void DrawUserThumbnail(ImDrawList* draw, const ImRect& area, bool current)
    {
        const float scale = EditorPreferences::Get().UiScale;
        draw->AddRect(area.Min, area.Max, DimColorU32(current ? 0.8f : 0.5f),
                      2.0f * scale, 0, (std::max)(1.0f, scale));
        const char* icon = EditorIcons::StarFill();
        const ImVec2 iconSize = ImGui::CalcTextSize(icon);
        draw->AddText(ImVec2(ImFloor(area.GetCenter().x - iconSize.x * 0.5f), ImFloor(area.GetCenter().y - iconSize.y * 0.5f)),
                      current ? EditorPreferences::AccentU32() : ImGui::GetColorU32(EditorPreferences::TextDim()), icon);
    }

    // 一覧の 1 行（配置図 + 名前 + 説明）。行全体がクリック対象。戻り値はクリックされたか
    bool DrawLayoutRow(const char* id, const char* name, const char* summary, bool current, bool allowOverlap,
                       const std::function<void(ImDrawList*, const ImRect&)>& drawThumbnail)
    {
        const float scale = EditorPreferences::Get().UiScale;
        const float lineHeight = ImGui::GetTextLineHeight();
        const float rowHeight = lineHeight * 2.0f + 6.0f * scale;
        const ImVec2 start = ImGui::GetCursorScreenPos();
        const ImGuiSelectableFlags flags = allowOverlap ? ImGuiSelectableFlags_AllowOverlap : ImGuiSelectableFlags_None;
        const bool clicked = ImGui::Selectable(id, current, flags, ImVec2(0.0f, rowHeight));
        const ImRect row(ImGui::GetItemRectMin(), ImGui::GetItemRectMax());

        ImDrawList* draw = ImGui::GetWindowDrawList();
        const float thumbHeight = rowHeight - 10.0f * scale;
        const float thumbWidth = ImFloor(thumbHeight * 1.6f);
        const ImRect thumb(ImVec2(start.x + 6.0f * scale, row.Min.y + (rowHeight - thumbHeight) * 0.5f),
                           ImVec2(start.x + 6.0f * scale + thumbWidth, row.Min.y + (rowHeight + thumbHeight) * 0.5f));
        drawThumbnail(draw, thumb);

        const float textX = thumb.Max.x + 10.0f * scale;
        const float textTop = row.Min.y + (rowHeight - lineHeight * 2.0f) * 0.5f;
        draw->AddText(ImVec2(textX, textTop), ImGui::GetColorU32(current ? EditorPreferences::Accent() : EditorPreferences::TextColor()),
                      name);
        if (summary && summary[0] != '\0')
        {
            // 説明は行幅で切る（右端のボタン分は空ける）
            const float clipRight = row.Max.x - (allowOverlap ? ImGui::GetFrameHeight() + 6.0f * scale : 18.0f * scale);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextDim());
            ImGui::RenderTextEllipsis(draw, ImVec2(textX, textTop + lineHeight), ImVec2(clipRight, textTop + lineHeight * 2.0f),
                                      clipRight, summary, nullptr, nullptr);
            ImGui::PopStyleColor();
        }
        if (current && !allowOverlap)
        {
            const char* mark = "●";
            const ImVec2 markSize = ImGui::CalcTextSize(mark);
            draw->AddText(ImVec2(row.Max.x - markSize.x - 8.0f * scale, row.Min.y + (rowHeight - markSize.y) * 0.5f),
                          EditorPreferences::AccentU32(), mark);
        }
        return clicked;
    }

    std::string TrimLayoutName(const char* text)
    {
        std::string name = text ? text : "";
        const auto first = name.find_first_not_of(" \t\r\n");
        if (first == std::string::npos)
        {
            return {};
        }
        const auto last = name.find_last_not_of(" \t\r\n");
        name = name.substr(first, last - first + 1);
        return name.size() > MaxLayoutNameBytes ? std::string{} : name;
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
    // タブの右クリックと任意表示のヘッダーで、ウィンドウメニューと同じ順序・分類を使う。
    const auto selected = registry.m_AreaTypes.find(area->Id);
    const auto& typeId = selected == registry.m_AreaTypes.end() ? area->Id : selected->second;
    auto drawEditorTypes = [&](bool combo) {
        const std::string* group = nullptr;
        for (const auto& type : registry.m_Windows)
        {
            if (!type.Draw)
            {
                continue;
            }
            if (!group || *group != type.MenuGroup)
            {
                group = &type.MenuGroup;
                ImGui::SeparatorText(group->empty() ? "その他" : group->c_str());
            }
            const bool current = type.Id == typeId;
            if (combo ? ImGui::Selectable(type.Label.c_str(), current)
                      : ImGui::MenuItem(type.Label.c_str(), nullptr, current))
            {
                registry.m_PendingTypes[area->Id] = type.Id;
            }
            if (combo && current)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
    };
    // 低い画面でも最大化・復元・閉じるが長いタイプ一覧の下に隠れないよう、領域操作を先頭に置く。
    if (ImGui::BeginPopupContextItem("##AreaTabMenu"))
    {
        const bool maximizedNow = workspaces.IsMaximized(area->Id);
        if (ImGui::MenuItem(maximizedNow ? "元の配置に戻す" : "この領域を最大化", "Shift+Space"))
        {
            workspaces.RequestMaximize(area->Id);
        }
        ImGui::MenuItem("パネルヘッダーを表示", nullptr, &EditorPreferences::Get().ShowAreaHeaders);
        if (ImGui::MenuItem("閉じる"))
        {
            *area->Visible = false;
        }
        drawEditorTypes(false);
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
    const auto& style = ImGui::GetStyle();
    const auto preview = label.substr(0, label.find("###"));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x, uiScale));
    const float titleWidth = ImGui::CalcTextSize(preview.c_str()).x + style.FramePadding.x * 2 + ImGui::GetFrameHeight();
    const float width = (std::min)(ImGui::GetContentRegionAvail().x, (std::max)(200.0f * uiScale, titleWidth));
    ImGui::SetNextItemWidth((std::max)(1.0f, width));
    if (ImGui::BeginCombo("##EditorType", preview.c_str(), ImGuiComboFlags_HeightLarge))
    {
        drawEditorTypes(true);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("%s\n配置とサイズを維持して、この領域の機能を切り替えます", preview.c_str());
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
    // 表示するウィンドウと配置は、ワークスペースの種類に対応するレイアウトプリセットから決める
    ResetWorkspaceLayout(workspace, DefaultPresetFor(preset));
    return workspace;
}

void EditorWorkspaceManager::ResetWorkspaceLayout(Workspace& workspace, const std::string& presetId)
{
    const LayoutPreset* preset = FindPreset(presetId);
    if (!preset)
    {
        preset = FindPreset(kDefaultPresetId);
    }
    workspace.LayoutPreset = preset->Id;
    workspace.LayoutName = preset->Name;
    workspace.VisibleWindows = PresetWindowIds(*preset);
    workspace.AreaTypes.clear();
    workspace.Layout.clear();
    workspace.SelectedTabs.clear();
    workspace.MaximizedArea.clear();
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
    if (persistent)
    {
        LoadLayoutLibrary();
    }
    if (persistent && Load())
    {
        MigrateDefaultLayout();
        ApplyActive();
        return;
    }
    for (size_t i = 0; i < kStandardWorkspaces; ++i)
    {
        m_Workspaces.push_back(MakeWorkspace(kWorkspaceKinds[i].Name, kWorkspaceKinds[i].Preset));
    }
    m_LayoutRevision = kDefaultLayoutRevision;

    // レイアウト形式 2：UE に近い既定配置（旧形式の保存済み配置は引き継がない）
    ApplyActive();
}

void EditorWorkspaceManager::MigrateDefaultLayout()
{
    if (m_LayoutRevision >= kDefaultLayoutRevision)
    {
        return;
    }
    if (m_LayoutRevision < 4)
    {
        AddMissingWorkspaces();
    }
    for (auto& workspace : m_Workspaces)
    {
        if (m_LayoutRevision >= 3 || workspace.Preset != "Layout")
        {
            continue;
        }
        // 使っていた配置は消さずに「保存したレイアウト」へ退避する（右上のレイアウトメニューからいつでも戻せる）
        if (!workspace.Layout.empty() && m_UserLayouts.size() < MaxUserLayouts)
        {
            const std::string baseName = "以前の配置 - " + workspace.Name;
            std::string name = baseName;
            for (int suffix = 2; FindUserLayout(name); ++suffix)
            {
                name = baseName + " (" + std::to_string(suffix) + ")";
            }
            m_UserLayouts.push_back({name, workspace.Layout, workspace.VisibleWindows, workspace.AreaTypes,
                                     workspace.SelectedTabs});
        }
        ResetWorkspaceLayout(workspace, kDefaultPresetId);
    }
    m_LayoutRevision = kDefaultLayoutRevision;
    m_ForceSave = true;
    SaveLayoutLibrary();
}

void EditorWorkspaceManager::AddMissingWorkspaces()
{
    const std::string activeId = m_Active < m_Workspaces.size() ? m_Workspaces[m_Active].Id : std::string();
    size_t insertAt = 0;
    for (size_t i = 0; i < std::size(kWorkspaceKinds); ++i)
    {
        const auto& kind = kWorkspaceKinds[i];
        const auto existing = std::find_if(m_Workspaces.begin(), m_Workspaces.end(), [&](const Workspace& workspace) {
            return workspace.Preset == kind.Preset;
        });
        if (existing != m_Workspaces.end())
        {
            if (kind.OldName && existing->Name == kind.OldName)
            {
                existing->Name = kind.Name;
            }
            insertAt = static_cast<size_t>(existing - m_Workspaces.begin()) + 1;
        }
        else if (i < kStandardWorkspaces && m_Workspaces.size() < MaxWorkspaces)
        {
            // 並びは標準の順に合わせる（直前の種類のすぐ後ろへ入れる）
            m_Workspaces.insert(m_Workspaces.begin() + static_cast<std::ptrdiff_t>(insertAt), MakeWorkspace(kind.Name, kind.Preset));
            ++insertAt;
        }
    }
    for (size_t i = 0; i < m_Workspaces.size(); ++i)
    {
        if (m_Workspaces[i].Id == activeId)
        {
            m_Active = i;
        }
    }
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
        if (ImGuiTabItem* tab = ImGui::TabBarFindTabByID(tabBar, it->second))
        {
            // 最後に現れたパネルにフォーカスが残っていると、復元が終わった次のフレームに
            // ImGui がそのパネルのタブへ戻してしまう。前面にするタブへフォーカスも移す
            const ImGuiContext& context = *ImGui::GetCurrentContext();
            const ImGuiWindow* focused = context.NavWindow ? context.NavWindow->RootWindow : nullptr;
            if (focused && focused->DockNode == node && focused->TabId != it->second && tab->Window && !context.ActiveId)
            {
                ImGui::FocusWindow(tab->Window);
            }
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
    if (m_Action == Action::ApplyLayout || m_Action == Action::SaveLayoutAs)
    {
        // CaptureActive 済みなので、アクティブなワークスペースには現在の配置が入っている
        const Action action = m_Action;
        const std::string argument = m_ActionId;
        m_Action = Action::None;
        m_ActionId.clear();
        if (action == Action::ApplyLayout)
        {
            ApplyLayoutAction(argument);
        }
        else
        {
            SaveLayoutAsAction(argument);
        }
        Save();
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
                auto& workspace = m_Workspaces[target];
                ResetWorkspaceLayout(workspace, DefaultPresetFor(workspace.Preset));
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
        // 右端に設定の細かさを置く。どのワークスペースにいても、同じ場所で切り替えられる
        const float control = ImGui::CalcTextSize("表示: デバッグ").x + ImGui::GetFrameHeight() + ImGui::GetStyle().FramePadding.x * 2;
        DrawTabs(control + ImGui::GetFrameHeight());
        const float right = ImGui::GetWindowWidth() - control - ImGui::GetStyle().WindowPadding.x;
        ImGui::SameLine();
        if (right > ImGui::GetCursorPosX())
        {
            ImGui::SetCursorPosX(right);
            EditorPreferences::DrawDetailLevelControl();
        }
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
        const auto& workspace = m_Workspaces[m_Active];
        const LayoutPreset* preset = FindPreset(workspace.LayoutPreset);
        if (!preset)
        {
            preset = FindPreset(DefaultPresetFor(workspace.Preset));
        }
        const auto isVisible = [&](const std::string& id) {
            return std::any_of(m_Registry.Windows().begin(), m_Registry.Windows().end(), [&](const auto& window) {
                return window.Id == id && *window.Visible;
            });
        };
        const auto slotVisible = [&](DockSlot slot) {
            return std::any_of(preset->Windows.begin(), preset->Windows.end(), [&](const PresetWindow& window) {
                return window.Slot == slot && isVisible(window.Id);
            });
        };
        // プリセットに無いウィンドウ（後から開いたもの）は右列にタブで置く。右列が無ければ中央
        const bool hasUnassigned =
            std::any_of(m_Registry.Windows().begin(), m_Registry.Windows().end(), [&](const auto& window) {
                return *window.Visible && !window.DockTitle.empty() &&
                       std::none_of(preset->Windows.begin(), preset->Windows.end(),
                                    [&](const PresetWindow& slot) { return window.Id == slot.Id; });
            });
        const bool usesLeft = slotVisible(DockSlot::Left);
        const bool usesLeftBottom = slotVisible(DockSlot::LeftBottom);
        const bool usesRight = slotVisible(DockSlot::Right) || hasUnassigned;
        const bool usesRightBottom = slotVisible(DockSlot::RightBottom);
        const bool hasLeft = preset->LeftWidth > 0.0f && (usesLeft || usesLeftBottom);
        const bool hasRight = preset->RightWidth > 0.0f && (usesRight || usesRightBottom);
        const bool hasBottom = preset->BottomHeight > 0.0f && slotVisible(DockSlot::Bottom);

        // 左右の列を先に切り出し、下段は中央列だけに置く（左右の列は縦いっぱいに使う）
        ImGuiID center = root;
        ImGuiID left = 0;
        ImGuiID leftBottom = 0;
        ImGuiID right = 0;
        ImGuiID rightBottom = 0;
        ImGuiID bottom = 0;
        if (hasRight)
        {
            right = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, preset->RightWidth, nullptr, &center);
        }
        if (hasLeft)
        {
            // 右列を切り出した残りに対する割合へ換算して、画面幅に対する割合を保つ
            const float remaining = hasRight ? 1.0f - preset->RightWidth : 1.0f;
            left = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, preset->LeftWidth / remaining, nullptr, &center);
        }
        if (hasBottom)
        {
            bottom = ImGui::DockBuilderSplitNode(center, ImGuiDir_Down, preset->BottomHeight, nullptr, &center);
        }
        if (hasLeft && usesLeft && usesLeftBottom)
        {
            leftBottom = ImGui::DockBuilderSplitNode(left, ImGuiDir_Down, 1.0f - preset->LeftTopRatio, nullptr, &left);
        }
        if (hasRight && usesRight && usesRightBottom)
        {
            rightBottom = ImGui::DockBuilderSplitNode(right, ImGuiDir_Down, 1.0f - preset->RightTopRatio, nullptr, &right);
        }
        const auto nodeFor = [&](DockSlot slot) -> ImGuiID {
            ImGuiID node = 0;
            switch (slot)
            {
                case DockSlot::Left:
                    node = left;
                    break;
                case DockSlot::LeftBottom:
                    node = leftBottom ? leftBottom : left;
                    break;
                case DockSlot::Right:
                    node = right;
                    break;
                case DockSlot::RightBottom:
                    node = rightBottom ? rightBottom : right;
                    break;
                case DockSlot::Bottom:
                    node = bottom;
                    break;
                case DockSlot::Center:
                    break;
            }
            return node ? node : center;
        };
        const auto stableTitle = [&](const EditorWindowDefinition& window) {
            return window.Draw ? "###EditorArea_" + window.Id : window.DockTitle;
        };

        // プリセットの順にドッキングし、各区画の先頭のウィンドウを前面のタブにする
        std::unordered_set<ImGuiID> nodesWithFront;
        std::vector<std::string> frontTabs;
        for (const auto& slot : preset->Windows)
        {
            const auto window = std::find_if(m_Registry.Windows().begin(), m_Registry.Windows().end(),
                                             [&](const auto& candidate) { return candidate.Id == slot.Id; });
            if (window == m_Registry.Windows().end() || !*window->Visible || window->DockTitle.empty())
            {
                continue;
            }
            const ImGuiID node = nodeFor(slot.Slot);
            const auto title = window->Draw ? m_Registry.AreaTitle(*window) : window->DockTitle;
            ImGui::DockBuilderDockWindow(title.c_str(), node);
            if (nodesWithFront.insert(node).second)
            {
                frontTabs.push_back(stableTitle(*window));
            }
        }
        for (const auto& window : m_Registry.Windows())
        {
            const bool inPreset = std::any_of(preset->Windows.begin(), preset->Windows.end(),
                                              [&](const PresetWindow& slot) { return window.Id == slot.Id; });
            if (inPreset || !*window.Visible || window.DockTitle.empty())
            {
                continue;
            }
            const auto title = window.Draw ? m_Registry.AreaTitle(window) : window.DockTitle;
            ImGui::DockBuilderDockWindow(title.c_str(), nodeFor(DockSlot::Right));
        }
        ImGui::DockBuilderFinish(root);
        BeginTabRestore(frontTabs);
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
        // 古いファイルには無い。空のままなら、ドックの組み立て時にワークスペースの種類から決める
        if (value["layout_preset"].isString())
        {
            workspace.LayoutPreset = value["layout_preset"].asString();
        }
        if (value["layout_name"].isString())
        {
            workspace.LayoutName = value["layout_name"].asString();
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
    m_LayoutRevision = document["layout_revision"].isInt() ? document["layout_revision"].asInt() : 0;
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
    document["layout_revision"] = m_LayoutRevision;
    document["workspaces"] = Json::Value(Json::arrayValue);
    for (const auto& workspace : m_Workspaces)
    {
        Json::Value value(Json::objectValue);
        value["id"] = workspace.Id;
        value["name"] = workspace.Name;
        value["preset"] = workspace.Preset;
        value["layout"] = workspace.Layout;
        value["maximized"] = workspace.MaximizedArea;
        value["layout_preset"] = workspace.LayoutPreset;
        value["layout_name"] = workspace.LayoutName;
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


// ============================================================================ レイアウト（プリセット / 保存したレイアウト）
namespace
{
    // UTF-8 の文字境界で切り、収まらなければ末尾を「…」にする
    std::string FitTextToWidth(const std::string& text, float maxWidth)
    {
        if (ImGui::CalcTextSize(text.c_str()).x <= maxWidth)
        {
            return text;
        }
        const char* ellipsis = "…";
        const float ellipsisWidth = ImGui::CalcTextSize(ellipsis).x;
        size_t end = 0;
        size_t fitted = 0;
        while (end < text.size())
        {
            size_t next = end + 1;
            while (next < text.size() && (static_cast<unsigned char>(text[next]) & 0xC0) == 0x80)
            {
                ++next;
            }
            if (ImGui::CalcTextSize(text.c_str(), text.c_str() + next).x + ellipsisWidth > maxWidth)
            {
                break;
            }
            fitted = next;
            end = next;
        }
        return text.substr(0, fitted) + ellipsis;
    }

    std::string LayoutButtonLabel(const std::string& name)
    {
        const float scale = EditorPreferences::Get().UiScale;
        return std::string(EditorIcons::GridView()) + "  " + FitTextToWidth(name, 140.0f * scale) + "  " +
               EditorIcons::ChevronDown() + "###EditorLayoutButton";
    }
} // namespace

EditorWorkspaceManager::UserLayout* EditorWorkspaceManager::FindUserLayout(const std::string& name)
{
    for (auto& layout : m_UserLayouts)
    {
        if (layout.Name == name)
        {
            return &layout;
        }
    }
    return nullptr;
}

std::vector<EditorWorkspaceManager::LayoutEntry> EditorWorkspaceManager::LayoutEntries() const
{
    std::vector<LayoutEntry> entries;
    for (const auto& preset : LayoutPresets())
    {
        entries.push_back({std::string(kPresetKeyPrefix) + preset.Id, preset.Name, true});
    }
    for (const auto& layout : m_UserLayouts)
    {
        entries.push_back({kUserKeyPrefix + layout.Name, layout.Name, false});
    }
    return entries;
}

void EditorWorkspaceManager::RequestApplyLayout(const std::string& key)
{
    if (m_Initialized && !m_Workspaces.empty())
    {
        Queue(Action::ApplyLayout, key);
    }
}

void EditorWorkspaceManager::RequestSaveLayoutAs(const std::string& name)
{
    if (m_Initialized && !m_Workspaces.empty() && !name.empty())
    {
        Queue(Action::SaveLayoutAs, name);
    }
}

void EditorWorkspaceManager::ApplyLayoutAction(const std::string& key)
{
    auto& workspace = m_Workspaces[m_Active];
    if (key.starts_with(kPresetKeyPrefix))
    {
        const std::string id = key.substr(std::strlen(kPresetKeyPrefix));
        if (!FindPreset(id))
        {
            return;
        }
        ResetWorkspaceLayout(workspace, id);
    }
    else if (key.starts_with(kUserKeyPrefix))
    {
        const UserLayout* layout = FindUserLayout(key.substr(std::strlen(kUserKeyPrefix)));
        if (!layout || layout->Layout.empty())
        {
            EditorShell::PushToast(EditorShell::LogLevel::Warning, "レイアウトが見つかりません");
            return;
        }
        workspace.Layout = layout->Layout;
        workspace.VisibleWindows = layout->VisibleWindows;
        workspace.AreaTypes = layout->AreaTypes;
        workspace.SelectedTabs = layout->SelectedTabs;
        workspace.MaximizedArea.clear();
        workspace.LayoutName = layout->Name;
    }
    else
    {
        return;
    }
    ApplyActive();
    m_ForceSave = true;
}

void EditorWorkspaceManager::SaveLayoutAsAction(const std::string& name)
{
    const auto& workspace = m_Workspaces[m_Active];
    if (workspace.Layout.empty())
    {
        EditorShell::PushToast(EditorShell::LogLevel::Warning, "配置がまだ確定していないため保存できません。もう一度お試しください");
        return;
    }
    UserLayout* layout = FindUserLayout(name);
    const bool overwrite = layout != nullptr;
    if (!layout)
    {
        if (m_UserLayouts.size() >= MaxUserLayouts)
        {
            EditorShell::PushToast(EditorShell::LogLevel::Warning, "保存できるレイアウトは 64 個までです。不要なものを削除してください");
            return;
        }
        m_UserLayouts.push_back({});
        layout = &m_UserLayouts.back();
        layout->Name = name;
    }
    layout->Layout = workspace.Layout;
    layout->VisibleWindows = workspace.VisibleWindows;
    layout->AreaTypes = workspace.AreaTypes;
    layout->SelectedTabs = workspace.SelectedTabs;
    m_Workspaces[m_Active].LayoutName = name;
    m_ForceSave = true;
    SaveLayoutLibrary();
    const std::string message = "レイアウト「" + name + (overwrite ? "」を上書き保存しました" : "」を保存しました");
    EditorShell::PushToast(EditorShell::LogLevel::Success, message.c_str());
}

void EditorWorkspaceManager::LoadLayoutLibrary()
{
    m_UserLayouts.clear();
    std::error_code error;
    if (!std::filesystem::exists(LayoutLibraryPath, error) ||
        std::filesystem::file_size(LayoutLibraryPath, error) > 32 * 1024 * 1024 || error)
    {
        return;
    }
    std::ifstream input(LayoutLibraryPath, std::ios::binary);
    Json::Value document;
    Json::CharReaderBuilder reader;
    std::string parseError;
    if (!input || !Json::parseFromStream(reader, input, &document, &parseError) || !document.isObject() ||
        !document["layouts"].isArray())
    {
        m_LibraryError = "Save/editor_layouts.json を読み込めませんでした";
        return;
    }
    const auto readStrings = [](const Json::Value& array) {
        std::vector<std::string> values;
        if (array.isArray())
        {
            for (const auto& value : array)
            {
                if (value.isString() && !value.asString().empty())
                {
                    values.push_back(value.asString());
                }
            }
        }
        return values;
    };
    for (const auto& value : document["layouts"])
    {
        if (m_UserLayouts.size() >= MaxUserLayouts)
        {
            break;
        }
        if (!value.isObject() || !value["name"].isString() || !value["layout"].isString())
        {
            continue;
        }
        UserLayout layout;
        layout.Name = TrimLayoutName(value["name"].asCString());
        layout.Layout = value["layout"].asString();
        if (layout.Name.empty() || layout.Layout.empty() || FindUserLayout(layout.Name))
        {
            continue;
        }
        layout.VisibleWindows = readStrings(value["visible"]);
        layout.SelectedTabs = readStrings(value["selected_tabs"]);
        if (value["types"].isObject())
        {
            for (const auto& area : value["types"].getMemberNames())
            {
                if (value["types"][area].isString())
                {
                    layout.AreaTypes[area] = value["types"][area].asString();
                }
            }
        }
        m_UserLayouts.push_back(std::move(layout));
    }
}

void EditorWorkspaceManager::SaveLayoutLibrary()
{
    if (!m_Persistent)
    {
        return;
    }
    Json::Value document(Json::objectValue);
    document["version"] = 1;
    document["layouts"] = Json::Value(Json::arrayValue);
    for (const auto& layout : m_UserLayouts)
    {
        Json::Value value(Json::objectValue);
        value["name"] = layout.Name;
        value["layout"] = layout.Layout;
        value["visible"] = Json::Value(Json::arrayValue);
        for (const auto& id : layout.VisibleWindows)
        {
            value["visible"].append(id);
        }
        value["selected_tabs"] = Json::Value(Json::arrayValue);
        for (const auto& name : layout.SelectedTabs)
        {
            value["selected_tabs"].append(name);
        }
        value["types"] = Json::Value(Json::objectValue);
        for (const auto& [area, type] : layout.AreaTypes)
        {
            value["types"][area] = type;
        }
        document["layouts"].append(std::move(value));
    }
    Json::StreamWriterBuilder writer;
    writer["indentation"] = "  ";
    const std::string contents = Json::writeString(writer, document);
    if (contents == m_LibraryLastSaved)
    {
        return;
    }
    std::error_code directoryError;
    std::filesystem::create_directories("Save", directoryError);
    if (directoryError)
    {
        m_LibraryError = directoryError.message();
        return;
    }
    if (WriteAssetFile(LayoutLibraryPath, contents, m_LibraryError))
    {
        m_LibraryLastSaved = contents;
        m_LibraryError.clear();
    }
}

std::string EditorWorkspaceManager::DisplayedLayoutName() const
{
    if (m_Workspaces.empty())
    {
        return {};
    }
    const auto& workspace = m_Workspaces[m_Active];
    if (!workspace.LayoutName.empty())
    {
        return workspace.LayoutName;
    }
    // 名前を持たない古い保存データ：配置があればユーザーが組んだもの、無ければ種類ごとの初期レイアウト
    if (!workspace.Layout.empty())
    {
        return "カスタム配置";
    }
    const LayoutPreset* preset = FindPreset(DefaultPresetFor(workspace.Preset));
    return preset ? preset->Name : "レイアウト";
}

float EditorWorkspaceManager::LayoutButtonWidth() const
{
    if (!m_Initialized || m_Workspaces.empty())
    {
        return 0.0f;
    }
    return ImGui::CalcTextSize(LayoutButtonLabel(DisplayedLayoutName()).c_str(), nullptr, true).x +
           ImGui::GetStyle().FramePadding.x * 2.0f;
}

void EditorWorkspaceManager::DrawLayoutButton()
{
    if (!m_Initialized || m_Workspaces.empty())
    {
        return;
    }
    const float scale = EditorPreferences::Get().UiScale;
    const bool popupOpen = ImGui::IsPopupOpen(kLayoutPopupId);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 10.0f * scale);
    // 開いている間はアクセント色の枠で「今このメニューを操作中」を示す
    ImGui::PushStyleColor(ImGuiCol_Button, popupOpen ? ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive)
                                                     : ImGui::GetStyleColorVec4(ImGuiCol_FrameBg));
    const bool clicked = ImGui::Button(LayoutButtonLabel(DisplayedLayoutName()).c_str());
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    const ImVec2 buttonMin = ImGui::GetItemRectMin();
    const ImVec2 buttonMax = ImGui::GetItemRectMax();
    if (popupOpen)
    {
        ImGui::GetWindowDrawList()->AddRect(buttonMin, buttonMax, EditorPreferences::AccentU32(), 10.0f * scale, 0,
                                            (std::max)(1.0f, scale));
    }
    ImGui::SetItemTooltip("レイアウト: %s\nパネル配置の切り替え・保存", DisplayedLayoutName().c_str());
    if (clicked)
    {
        ImGui::OpenPopup(kLayoutPopupId);
        m_RenamingLayout.clear();
        m_NewLayoutName[0] = '\0';
    }

    // ボタンの右端にそろえて下へ開く（画面の右上から外にはみ出さない）
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(buttonMax.x, buttonMax.y + 6.0f * scale), ImGuiCond_Appearing, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowSizeConstraints(ImVec2(340.0f * scale, 0.0f),
                                        ImVec2(400.0f * scale, (std::max)(200.0f, viewport->WorkSize.y * 0.85f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f * scale, 10.0f * scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 8.0f * scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(6.0f * scale, 3.0f * scale));
    const bool open = ImGui::BeginPopup(kLayoutPopupId);
    ImGui::PopStyleVar(3);
    if (open)
    {
        // 上端のアクセントの線：メニューとボタンの対応を示す
        const ImVec2 windowMin = ImGui::GetWindowPos();
        const float windowWidth = ImGui::GetWindowWidth();
        ImGui::GetWindowDrawList()->AddRectFilled(
            ImVec2(windowMin.x + 8.0f * scale, windowMin.y), ImVec2(windowMin.x + windowWidth - 8.0f * scale, windowMin.y + 2.0f * scale),
            EditorPreferences::AccentU32());
        DrawLayoutMenuContents();
        ImGui::EndPopup();
    }
}

void EditorWorkspaceManager::DrawLayoutMenuContents()
{
    if (!m_Initialized || m_Workspaces.empty())
    {
        return;
    }
    const float scale = EditorPreferences::Get().UiScale;
    const auto& workspace = m_Workspaces[m_Active];
    // 最後に反映したもの：保存したレイアウトの名前が優先。プリセットは名前まで一致したときだけ「反映中」とする
    const bool userLayoutCurrent = FindUserLayout(workspace.LayoutName) != nullptr;

    // ウィンドウメニューのサブメニュー（自動サイズ）でも一覧が詰まらないよう、最小幅を確保する
    const float minWidth = 330.0f * scale;
    ImGui::Dummy(ImVec2(minWidth, 0.0f));
    ImGui::TextUnformatted("レイアウト");
    ImGui::SameLine();
    ImGui::TextDisabled("反映先: %s", workspace.Name.c_str());
    ImGui::SetItemTooltip("選んだレイアウトは、今のワークスペースに反映されます");

    // ---- プリセット
    for (const char* category : {kGeneralCategory, kPurposeCategory})
    {
        ImGui::SeparatorText(category);
        for (const auto& preset : LayoutPresets())
        {
            if (preset.Category != category)
            {
                continue;
            }
            const bool current = !userLayoutCurrent && workspace.LayoutPreset == preset.Id &&
                                 workspace.LayoutName == preset.Name;
            ImGui::PushID(preset.Id);
            if (DrawLayoutRow("##PresetRow", preset.Name, preset.Summary, current, false,
                              [&](ImDrawList* draw, const ImRect& rect) { DrawPresetThumbnail(draw, rect, preset, current); }))
            {
                RequestApplyLayout(std::string(kPresetKeyPrefix) + preset.Id);
            }
            ImGui::SetItemTooltip("%s\nクリックで反映（今の配置は「名前を付けて保存」で残せます）", preset.Summary);
            ImGui::PopID();
        }
    }

    // ---- 保存したレイアウト
    ImGui::SeparatorText("保存したレイアウト");
    std::string deleteName;
    if (m_UserLayouts.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::TextDim());
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + minWidth);
        ImGui::TextUnformatted("まだありません。パネルを好きな配置にしてから、下の欄で名前を付けて保存します。");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
    }
    for (auto& layout : m_UserLayouts)
    {
        ImGui::PushID(layout.Name.c_str());
        const bool current = workspace.LayoutName == layout.Name;
        if (m_RenamingLayout == layout.Name)
        {
            // 名前の変更：Enter で確定、Esc / 欄の外で取り消し
            if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-FLT_MIN);
            const bool submitted = ImGui::InputText("##RenameLayout", m_RenameLayoutBuffer, sizeof(m_RenameLayoutBuffer),
                                                    ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
            const std::string newName = TrimLayoutName(m_RenameLayoutBuffer);
            const bool duplicate = newName != layout.Name && FindUserLayout(newName);
            if (submitted)
            {
                if (!newName.empty() && !duplicate)
                {
                    for (auto& other : m_Workspaces)
                    {
                        if (other.LayoutName == layout.Name)
                        {
                            other.LayoutName = newName;
                        }
                    }
                    layout.Name = newName;
                    SaveLayoutLibrary();
                    m_ForceSave = true;
                }
                m_RenamingLayout.clear();
            }
            else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || ImGui::IsItemDeactivated())
            {
                m_RenamingLayout.clear();
            }
            else if (duplicate)
            {
                ImGui::TextColored(EditorPreferences::Warning(), "同じ名前のレイアウトがあります");
            }
            ImGui::PopID();
            continue;
        }

        const std::string summary = "パネル " + std::to_string(layout.VisibleWindows.size()) + " 枚";
        const float rowTop = ImGui::GetCursorPosY();
        const float rowLeft = ImGui::GetCursorPosX();
        const float rowWidth = ImGui::GetContentRegionAvail().x;
        if (DrawLayoutRow("##UserRow", layout.Name.c_str(), summary.c_str(), current, true,
                          [&](ImDrawList* draw, const ImRect& rect) { DrawUserThumbnail(draw, rect, current); }))
        {
            RequestApplyLayout(kUserKeyPrefix + layout.Name);
        }
        ImGui::SetItemTooltip("クリックで反映\n右クリック / ⋯: 上書き・名前変更・削除");
        const bool openMenuByRightClick = ImGui::IsItemClicked(ImGuiMouseButton_Right);
        const float rowHeight = ImGui::GetItemRectSize().y;
        const ImVec2 rowEnd = ImGui::GetCursorPos();

        // 行の右端の「⋯」
        const float buttonSize = ImGui::GetFrameHeight();
        ImGui::SetCursorPos(ImVec2(rowLeft + rowWidth - buttonSize - 2.0f * scale, rowTop + (rowHeight - buttonSize) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
        const std::string moreLabel = std::string(EditorIcons::More()) + "##LayoutMore";
        const bool moreClicked = ImGui::Button(moreLabel.c_str(), ImVec2(buttonSize, buttonSize));
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("その他の操作");
        ImGui::SetCursorPos(rowEnd);
        if (moreClicked || openMenuByRightClick)
        {
            ImGui::OpenPopup("##UserLayoutMenu");
        }
        if (ImGui::BeginPopup("##UserLayoutMenu"))
        {
            ImGui::TextDisabled("%s", layout.Name.c_str());
            ImGui::Separator();
            if (ImGui::MenuItem("反映"))
            {
                RequestApplyLayout(kUserKeyPrefix + layout.Name);
                ImGui::CloseCurrentPopup();
            }
            if (ImGui::MenuItem("現在の配置で上書き保存"))
            {
                RequestSaveLayoutAs(layout.Name);
            }
            if (ImGui::MenuItem("名前を変更"))
            {
                m_RenamingLayout = layout.Name;
                snprintf(m_RenameLayoutBuffer, sizeof(m_RenameLayoutBuffer), "%s", layout.Name.c_str());
            }
            ImGui::Separator();
            // 削除は 2 段階（サブメニューで確認）にして、誤クリックで消えないようにする
            ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Error());
            if (ImGui::BeginMenu("削除"))
            {
                ImGui::PopStyleColor();
                const std::string confirm = "「" + layout.Name + "」を削除（元に戻せません）";
                ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Error());
                if (ImGui::MenuItem(confirm.c_str()))
                {
                    deleteName = layout.Name;
                }
                ImGui::PopStyleColor();
                ImGui::EndMenu();
            }
            else
            {
                ImGui::PopStyleColor();
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (!deleteName.empty())
    {
        std::erase_if(m_UserLayouts, [&](const UserLayout& layout) { return layout.Name == deleteName; });
        for (auto& other : m_Workspaces)
        {
            if (other.LayoutName == deleteName)
            {
                other.LayoutName = "カスタム配置"; // 配置そのものはワークスペースに残っている
            }
        }
        m_ForceSave = true;
        SaveLayoutLibrary();
        const std::string message = "レイアウト「" + deleteName + "」を削除しました";
        EditorShell::PushToast(EditorShell::LogLevel::Info, message.c_str());
    }

    // ---- 名前を付けて保存
    ImGui::SeparatorText("現在の配置を保存");
    const std::string newName = TrimLayoutName(m_NewLayoutName);
    const bool exists = !newName.empty() && FindUserLayout(newName);
    const char* saveLabel = exists ? "上書き" : "保存";
    const float saveWidth = ImGui::CalcTextSize("上書き").x + ImGui::GetStyle().FramePadding.x * 2.0f + 8.0f * scale;
    ImGui::SetNextItemWidth((std::max)(60.0f * scale, ImGui::GetContentRegionAvail().x - saveWidth - ImGui::GetStyle().ItemSpacing.x));
    const bool entered = ImGui::InputTextWithHint("##NewLayoutName", "レイアウト名（例: ライティング調整）", m_NewLayoutName,
                                                  sizeof(m_NewLayoutName), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    ImGui::BeginDisabled(newName.empty() || (!exists && m_UserLayouts.size() >= MaxUserLayouts));
    if (exists)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, EditorPreferences::Warning());
    }
    const bool saveClicked = ImGui::Button(saveLabel, ImVec2(saveWidth, 0.0f));
    if (exists)
    {
        ImGui::PopStyleColor();
    }
    ImGui::EndDisabled();
    if ((saveClicked || entered) && !newName.empty())
    {
        RequestSaveLayoutAs(newName);
        m_NewLayoutName[0] = '\0';
        ImGui::CloseCurrentPopup();
    }
    if (exists)
    {
        ImGui::TextColored(EditorPreferences::Warning(), "同じ名前のレイアウトを上書きします");
    }
    else if (m_NewLayoutName[0] != '\0' && newName.empty())
    {
        ImGui::TextColored(EditorPreferences::Warning(), "名前が空か、長すぎます");
    }
    else
    {
        ImGui::TextDisabled("パネルの配置・表示中のパネル・エディタータイプを保存します");
    }

    ImGui::Separator();
    if (ImGui::Selectable("このワークスペースを初期レイアウトに戻す"))
    {
        RequestReset();
    }
    if (!m_LibraryError.empty())
    {
        ImGui::TextColored(EditorPreferences::Error(), "レイアウトの保存エラー");
        ImGui::SetItemTooltip("%s", m_LibraryError.c_str());
    }
}
