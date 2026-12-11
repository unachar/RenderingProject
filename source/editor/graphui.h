#pragma once
#include "graphvisuals.h"
#include "editorvectoricons.h"
#include "editormenus.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

// マテリアルグラフと Niagara で共有する、グラフエディターの周辺 UI
// （ツールバー、キャンバス上の操作ボタン、ミニマップ、パンくずリスト、ステータスバー、ノードパレット）
namespace GraphUI
{
    namespace Nodes = ax::NodeEditor;

    inline const ImVec4 kWarningColor{0.98f, 0.78f, 0.25f, 1.0f};
    inline const ImVec4 kErrorColor{1.0f, 0.42f, 0.36f, 1.0f};
    inline const ImVec4 kSaveAccentColor{0.16f, 0.38f, 0.66f, 0.85f};

    // ============================================================ ズームしても文字をくっきり描く
    // ノードエディターはキャンバスを頂点の拡大で描くので、そのままでは等倍で作ったグリフを引き伸ばした
    // ぼやけた文字になる。ImGui 1.92 の動的フォントで、拡大率に合わせた密度でグリフを作り直す。
    // Nodes::Begin の後（と Resume の後）に SetCanvasFontDensity(CanvasFontDensity())、
    // Suspend / End の後に SetCanvasFontDensity(1.0f) を呼ぶ（画面座標のポップアップは等倍に戻す）。
    inline float CanvasFontDensity()
    {
        // GetCurrentZoom は「1 画面画素あたりのキャンバス単位」（1 未満 = 拡大表示）なので、拡大率はその逆数。
        // 少しずつ変わるズームのたびにアトラスへ新しい大きさを焼かないよう、1/4 刻みに丸める
        const float zoom = Nodes::GetCurrentZoom();
        const float magnification = std::isfinite(zoom) && zoom > 1e-4f ? 1.0f / zoom : 1.0f;
        return std::clamp(std::ceil(magnification * 4.0f) / 4.0f, 1.0f, 4.0f);
    }

    inline void SetCanvasFontDensity(float density)
    {
#if defined(IMGUI_VERSION_NUM) && IMGUI_VERSION_NUM >= 19200
        ImGui::SetFontRasterizerDensity(density);
#else
        (void)density;
#endif
    }

    // ============================================================ ツールバー
    // フラットなボタン（ホバー時だけ背景を出す）と詰めた余白。スコープを抜けると元に戻る
    class ToolbarScope
    {
      public:
        ToolbarScope()
        {
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 3.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(3.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        }
        ~ToolbarScope()
        {
            ImGui::PopStyleColor();
            ImGui::PopStyleVar(3);
        }
        ToolbarScope(const ToolbarScope&) = delete;
        ToolbarScope& operator=(const ToolbarScope&) = delete;
    };

    // 次の項目を同じ行に置く。右端に余裕がなければ改行する
    inline void ContinueToolbar()
    {
        const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        if (ImGui::GetItemRectMax().x + ImGui::GetStyle().ItemSpacing.x + 120.0f < right)
        {
            ImGui::SameLine();
        }
    }

    // ツールバーのグループ同士を、細い縦線で区切る
    inline void ToolbarDivider()
    {
        ContinueToolbar();
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetFrameHeight();
        const float x = pos.x + 4.0f;
        ImGui::GetWindowDrawList()->AddLine(ImVec2(x, pos.y + height * 0.22f), ImVec2(x, pos.y + height * 0.78f),
                                            ImGui::GetColorU32(ImGuiCol_Separator));
        ImGui::Dummy(ImVec2(9.0f, height));
        ContinueToolbar();
    }

    // accent が true のときだけ背景色を付けるボタン（未保存の Save など）
    inline bool AccentButton(const char* label, bool accent, const ImVec4& color = kSaveAccentColor)
    {
        if (accent)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, color);
        }
        const bool pressed = ImGui::Button(label);
        if (accent)
        {
            ImGui::PopStyleColor();
        }
        return pressed;
    }

    // UE5 のアセットエディターと同じ「アイコン + 文字」のツールバーボタン。text が空ならアイコンだけの正方形
    //  accent：背景を付けて目立たせる（未保存の保存など）
    //  iconColor：0 なら文字と同じ色。badge：0 以外ならアイコン右下に状態の丸印（UE のコンパイル状態）
    inline bool IconButton(const char* id, VectorIcons::Icon icon, const char* text, bool accent = false,
                           ImU32 iconColor = 0, ImU32 badge = 0, const ImVec4& accentColor = kSaveAccentColor)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        const float iconSize = ImGui::GetTextLineHeight();
        const bool hasText = text && text[0] != '\0';
        const float textWidth = hasText ? ImGui::CalcTextSize(text).x : 0.0f;
        const float width = style.FramePadding.x * 2.0f + iconSize + (hasText ? 5.0f + textWidth : 0.0f);
        const ImVec2 min = ImGui::GetCursorScreenPos();
        if (accent)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, accentColor);
        }
        ImGui::PushID(id);
        const bool pressed = ImGui::Button("##IconButton", ImVec2(width, ImGui::GetFrameHeight()));
        ImGui::PopID();
        if (accent)
        {
            ImGui::PopStyleColor();
        }
        // 文字色は無効状態（BeginDisabled）の半透明も反映される
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImU32 textColor = ImGui::GetColorU32(ImGuiCol_Text);
        ImU32 resolvedIcon = textColor;
        if (iconColor != 0)
        {
            ImVec4 tinted = ImGui::ColorConvertU32ToFloat4(iconColor);
            tinted.w *= style.Alpha;
            resolvedIcon = ImGui::ColorConvertFloat4ToU32(tinted);
        }
        const ImVec2 iconMin(min.x + style.FramePadding.x, min.y + style.FramePadding.y);
        VectorIcons::Draw(draw, iconMin, iconSize, icon, resolvedIcon);
        if (badge != 0)
        {
            const ImVec2 center(iconMin.x + iconSize - 1.0f, iconMin.y + iconSize - 1.0f);
            draw->AddCircleFilled(center, iconSize * 0.24f, ImGui::GetColorU32(ImGuiCol_WindowBg), 12);
            draw->AddCircleFilled(center, iconSize * 0.17f, badge, 12);
        }
        if (hasText)
        {
            draw->AddText(ImVec2(iconMin.x + iconSize + 5.0f, min.y + style.FramePadding.y), textColor, text);
        }
        return pressed;
    }

    // オン / オフを背景色で示すトグルボタン（チェックボックスより場所を取らない）
    inline bool ToolbarToggle(const char* label, bool& value)
    {
        const bool pressed = AccentButton(label, value, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
        if (pressed)
        {
            value = !value;
        }
        return pressed;
    }

    // 「?」にカーソルを乗せると説明を出す（常に表示していた説明文の代わり）
    inline void HelpMarker(const char* text)
    {
        ImGui::TextDisabled("(?)");
        ImGui::SetItemTooltip("%s", text);
    }

    // ============================================================ パンくずリスト
    // 「Material › 関数 › 関数」。クリックした段の番号を返す（最後の段＝今いる場所は押せない）。押されなければ -1
    inline int Breadcrumb(const std::vector<std::string>& parts)
    {
        int clicked = -1;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 2.0f));
        for (size_t i = 0; i < parts.size(); ++i)
        {
            ImGui::PushID(static_cast<int>(i));
            if (i > 0)
            {
                ImGui::SameLine();
                ImGui::TextDisabled("›");
                ImGui::SameLine();
            }
            const bool last = i + 1 == parts.size();
            if (last)
            {
                ImGui::TextUnformatted(parts[i].c_str());
            }
            else
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (ImGui::Selectable(parts[i].c_str(), false, 0, ImGui::CalcTextSize(parts[i].c_str())))
                {
                    clicked = static_cast<int>(i);
                }
                ImGui::PopStyleColor();
            }
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
        return clicked;
    }

    // ============================================================ ステータスバー
    // マテリアルと Niagara で、同じ位置（グラフの下）に同じ書式で状態を出す
    struct StatusInfo
    {
        bool Dirty = false;
        int NodeCount = -1; // 負の値は表示しない
        int LinkCount = -1;
        std::string Cost;        // 空なら表示しない（例: "~12 命令 · T2"）
        std::string CostTooltip; // 負荷の内訳
        int Errors = 0;
        int Warnings = 0;
        std::string Message; // 最後の状態メッセージ（灰色）
        std::string Error;   // エラーメッセージ（赤）
    };

    inline float StatusBarHeight()
    {
        return ImGui::GetFrameHeight() + 4.0f;
    }

    // 1 行に収まらない文字列は末尾を「…」で省略し、カーソルを乗せると全文を出す
    inline void ClippedText(const std::string& text, float maxWidth, const ImVec4& color)
    {
        const ImVec2 position = ImGui::GetCursorScreenPos();
        const float height = ImGui::GetTextLineHeight();
        const float width = (std::min)(ImGui::CalcTextSize(text.c_str()).x, (std::max)(maxWidth, 1.0f));
        ImGui::Dummy(ImVec2(width, height));
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), position, ImVec2(position.x + width, position.y + height),
                                  position.x + width, text.c_str(), nullptr, nullptr);
        ImGui::PopStyleColor();
        if (ImGui::CalcTextSize(text.c_str()).x > width)
        {
            ImGui::SetItemTooltip("%s", text.c_str());
        }
    }

    // 戻り値：エラー / 警告の数をクリックした
    inline bool StatusBar(const StatusInfo& info)
    {
        bool diagnosticsClicked = false;
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const float width = ImGui::GetContentRegionAvail().x;
        const float height = StatusBarHeight();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(min, ImVec2(min.x + width, min.y + height), ImGui::GetColorU32(ImGuiCol_MenuBarBg));
        draw->AddLine(min, ImVec2(min.x + width, min.y), ImGui::GetColorU32(ImGuiCol_Separator));
        ImGui::SetCursorScreenPos(ImVec2(min.x + 8.0f, min.y + 2.0f));
        ImGui::AlignTextToFramePadding();
        const float gap = 14.0f;

        // 左：保存状態、ノード数、負荷
        if (info.Dirty)
        {
            ImGui::TextColored(kWarningColor, "● 未保存");
        }
        else
        {
            ImGui::TextDisabled("保存済み");
        }
        if (info.NodeCount >= 0)
        {
            ImGui::SameLine(0.0f, gap);
            ImGui::TextDisabled("ノード %d · 接続 %d", info.NodeCount, (std::max)(info.LinkCount, 0));
        }
        if (!info.Cost.empty())
        {
            ImGui::SameLine(0.0f, gap);
            ImGui::TextDisabled("%s", info.Cost.c_str());
            if (!info.CostTooltip.empty())
            {
                ImGui::SetItemTooltip("%s", info.CostTooltip.c_str());
            }
        }
        if (info.Errors + info.Warnings > 0)
        {
            ImGui::SameLine(0.0f, gap);
            char label[96];
            snprintf(label, sizeof(label), "エラー %d · 警告 %d", info.Errors, info.Warnings);
            ImGui::PushStyleColor(ImGuiCol_Text, info.Errors > 0 ? kErrorColor : kWarningColor);
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 0.0f));
            diagnosticsClicked = ImGui::SmallButton(label);
            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);
            ImGui::SetItemTooltip("クリックで問題の一覧を開閉します");
        }

        // 右：メッセージ（エラーがあれば赤で優先）
        const std::string& message = info.Error.empty() ? info.Message : info.Error;
        if (!message.empty())
        {
            ImGui::SameLine(0.0f, gap);
            const float available = min.x + width - 8.0f - ImGui::GetCursorScreenPos().x;
            const float textWidth = (std::min)(ImGui::CalcTextSize(message.c_str()).x, available);
            ImGui::SetCursorScreenPos(ImVec2(min.x + width - 8.0f - textWidth, ImGui::GetCursorScreenPos().y));
            ClippedText(message, textWidth,
                        info.Error.empty() ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled) : kErrorColor);
        }
        ImGui::SetCursorScreenPos(ImVec2(min.x, min.y + height));
        ImGui::Dummy(ImVec2(0.0f, 0.0f));
        return diagnosticsClicked;
    }

    // ============================================================ キャンバス上の操作（Nodes::End() の直後に呼ぶ）
    // ノードエディターはノードを最後にまとめて描くので、キャンバスの中で描くとノードの下に隠れる。
    // キャンバスの後に作る小さな子ウィンドウとして描き、ノードより前に出す（クリックもノード操作より優先される）
    class CanvasOverlayWindow
    {
      public:
        CanvasOverlayWindow(const char* id, ImVec2 min, ImVec2 size) : m_Cursor(ImGui::GetCursorScreenPos())
        {
            ImGui::SetCursorScreenPos(min);
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::BeginChild(id, size, ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                  ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings);
        }
        ~CanvasOverlayWindow()
        {
            ImGui::EndChild();
            ImGui::PopStyleVar();
            // SetCursorScreenPos で戻すと「親の領域を広げた」扱いになり ImGui が警告するため、直接戻す
            ImGui::GetCurrentWindow()->DC.CursorPos = m_Cursor;
        }
        CanvasOverlayWindow(const CanvasOverlayWindow&) = delete;
        CanvasOverlayWindow& operator=(const CanvasOverlayWindow&) = delete;

      private:
        ImVec2 m_Cursor;
    };

    enum class OverlayAction
    {
        None,
        Frame,
        ToggleMinimap,
        ToggleMaximize,
    };

    // キャンバスの右上に半透明の操作ボタン（全体表示 / ミニマップ / 最大化）とズーム率を重ねる
    inline OverlayAction CanvasOverlay(ImVec2 canvasMin, ImVec2 canvasMax, bool minimapVisible, bool maximized)
    {
        OverlayAction action = OverlayAction::None;
        const float zoom = Nodes::GetCurrentZoom();
        char zoomText[16];
        snprintf(zoomText, sizeof(zoomText), "%d%%", zoom > 1e-4f ? static_cast<int>(100.0f / zoom + 0.5f) : 100);
        const char* labels[] = {"Frame", minimapVisible ? "Map ●" : "Map", maximized ? "戻す" : "最大化"};
        const ImVec2 padding(7.0f, 2.0f);
        float width = ImGui::CalcTextSize(zoomText).x + padding.x * 2.0f;
        for (const char* label : labels)
        {
            width += ImGui::CalcTextSize(label).x + padding.x * 2.0f + 2.0f;
        }
        const float height = ImGui::GetTextLineHeight() + padding.y * 2.0f;
        const ImVec2 min(canvasMax.x - width - 12.0f, canvasMin.y + 10.0f);
        const ImVec2 boxMin(min.x - 4.0f, min.y - 3.0f);
        const ImVec2 boxMax(min.x + width + 4.0f, min.y + height + 3.0f);
        CanvasOverlayWindow window("##GraphCanvasOverlayWindow", boxMin, ImVec2(boxMax.x - boxMin.x, boxMax.y - boxMin.y));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(boxMin, boxMax, IM_COL32(20, 20, 22, 190), 5.0f);
        draw->AddRect(boxMin, boxMax, IM_COL32(255, 255, 255, 28), 5.0f);
        ImGui::PushID("GraphCanvasOverlay"); // 子ウィンドウの中で Push / Pop を対にする
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, padding);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 3.0f);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::SetCursorScreenPos(ImVec2(min.x + padding.x, min.y + padding.y));
        ImGui::TextDisabled("%s", zoomText);
        float x = min.x + ImGui::CalcTextSize(zoomText).x + padding.x * 2.0f;
        const char* tooltips[] = {"すべてのノードが収まるように表示します", "ミニマップを表示 / 非表示",
                                  "グラフ以外のパネルを隠して広く使います"};
        const OverlayAction actions[] = {OverlayAction::Frame, OverlayAction::ToggleMinimap, OverlayAction::ToggleMaximize};
        for (int i = 0; i < 3; ++i)
        {
            ImGui::SetCursorScreenPos(ImVec2(x, min.y));
            if (ImGui::Button(labels[i]))
            {
                action = actions[i];
            }
            ImGui::SetItemTooltip("%s", tooltips[i]);
            x = ImGui::GetItemRectMax().x + 2.0f;
        }
        ImGui::PopStyleColor();
        ImGui::PopStyleVar(2);
        ImGui::PopID();
        return action;
    }

    // キャンバスの右下に全体図を描き、クリック / ドラッグした位置へ視点を移す
    // nodeColor：ノードの色（0 を返すと既定の灰色）
    inline void Minimap(ImVec2 canvasMin, ImVec2 canvasMax, const std::function<ImU32(uint64_t)>& nodeColor)
    {
        const int count = Nodes::GetOrderedNodeIds(nullptr, 0);
        if (count <= 0)
        {
            return;
        }
        std::vector<Nodes::NodeId> ids(static_cast<size_t>(count));
        Nodes::GetOrderedNodeIds(ids.data(), count);

        // 全ノードと今見えている範囲を含む矩形（キャンバス座標）
        const ImVec2 viewMin = Nodes::ScreenToCanvas(canvasMin);
        const ImVec2 viewMax = Nodes::ScreenToCanvas(canvasMax);
        ImVec2 boundsMin = viewMin;
        ImVec2 boundsMax = viewMax;
        for (const auto id : ids)
        {
            const ImVec2 position = Nodes::GetNodePosition(id);
            const ImVec2 size = Nodes::GetNodeSize(id);
            if (size.x <= 0.0f || !std::isfinite(position.x))
            {
                continue;
            }
            boundsMin = ImVec2((std::min)(boundsMin.x, position.x), (std::min)(boundsMin.y, position.y));
            boundsMax = ImVec2((std::max)(boundsMax.x, position.x + size.x), (std::max)(boundsMax.y, position.y + size.y));
        }

        const ImVec2 mapSize(180.0f, 120.0f);
        if (canvasMax.x - canvasMin.x < mapSize.x * 2.0f || canvasMax.y - canvasMin.y < mapSize.y * 1.6f)
        {
            return; // キャンバスが狭いときはグラフを優先する
        }
        const ImVec2 mapMin(canvasMax.x - mapSize.x - 12.0f, canvasMax.y - mapSize.y - 12.0f);
        const ImVec2 mapMax(mapMin.x + mapSize.x, mapMin.y + mapSize.y);
        const float boundsWidth = (std::max)(boundsMax.x - boundsMin.x, 1.0f);
        const float boundsHeight = (std::max)(boundsMax.y - boundsMin.y, 1.0f);
        const float scale = (std::min)((mapSize.x - 8.0f) / boundsWidth, (std::min)((mapSize.y - 8.0f) / boundsHeight, 1.0f));
        // 全体図を枠の中央に置く
        const ImVec2 origin(mapMin.x + (mapSize.x - boundsWidth * scale) * 0.5f,
                            mapMin.y + (mapSize.y - boundsHeight * scale) * 0.5f);
        const auto toMap = [&](ImVec2 p) {
            return ImVec2(origin.x + (p.x - boundsMin.x) * scale, origin.y + (p.y - boundsMin.y) * scale);
        };

        CanvasOverlayWindow window("##GraphMinimapWindow", mapMin, mapSize);
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(mapMin, mapMax, IM_COL32(16, 16, 18, 205), 4.0f);
        draw->AddRect(mapMin, mapMax, IM_COL32(255, 255, 255, 30), 4.0f);
        draw->PushClipRect(mapMin, mapMax, true);
        for (const auto id : ids)
        {
            const ImVec2 position = Nodes::GetNodePosition(id);
            const ImVec2 size = Nodes::GetNodeSize(id);
            if (size.x <= 0.0f || !std::isfinite(position.x))
            {
                continue;
            }
            ImU32 color = nodeColor ? nodeColor(static_cast<uint64_t>(id.Get())) : 0;
            if (color == 0)
            {
                color = IM_COL32(120, 120, 120, 255);
            }
            const ImVec2 a = toMap(position);
            const ImVec2 b = toMap(ImVec2(position.x + size.x, position.y + size.y));
            draw->AddRectFilled(a, ImVec2((std::max)(b.x, a.x + 2.0f), (std::max)(b.y, a.y + 2.0f)),
                                GraphVisuals::ShadeColor(color, 1.0f, Nodes::IsNodeSelected(id) ? 1.0f : 0.75f), 1.0f);
        }
        draw->AddRect(toMap(viewMin), toMap(viewMax), IM_COL32(255, 200, 90, 220), 2.0f, 0, 1.5f);
        draw->PopClipRect();

        ImGui::SetCursorScreenPos(mapMin);
        ImGui::InvisibleButton("##GraphMinimap", mapSize);
        if (ImGui::IsItemActive() && scale > 0.0f)
        {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const ImVec2 target(boundsMin.x + (mouse.x - origin.x) / scale, boundsMin.y + (mouse.y - origin.y) / scale);
            Nodes::NavigateToCanvasPoint(target, 0.0f);
        }
        ImGui::SetItemTooltip("クリック / ドラッグで移動");
    }

    // ============================================================ ノードパレット
    // 検索欄（開いたときにフォーカス）とカテゴリ別の一覧。allowed で使えるノードを絞る。
    // 選んだら chosen に入れて true を返す（呼び出し側でポップアップを閉じる）
    inline bool NodePalette(char* search, size_t searchSize, const std::function<bool(MaterialNodeKind)>& allowed,
                            MaterialNodeKind& chosen)
    {
        if (ImGui::IsWindowAppearing())
        {
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(240.0f);
        const bool enter = ImGui::InputTextWithHint("##NodeSearch", "ノードを検索", search, searchSize,
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
        const ImGuiTextFilter filter(search);
        if (filter.IsActive())
        {
            // 検索中はカテゴリを開かずに一覧表示。Enter で先頭を選ぶ
            bool first = true;
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (!allowed(definition.Kind) || !filter.PassFilter(definition.Name))
                {
                    continue;
                }
                const auto& category = GraphVisuals::Category(definition.Kind);
                const bool picked = EditorMenus::MenuItem(VectorIcons::Icon::Node, definition.Name, category.Name,
                                                          false, true, category.Color);
                if (picked || (enter && first))
                {
                    chosen = definition.Kind;
                    return true;
                }
                first = false;
            }
            if (first)
            {
                ImGui::TextDisabled("見つかりません");
            }
            return false;
        }
        // カテゴリ（定義の並び順で最初に出てきた順）
        std::vector<const char*> categories;
        for (const auto& definition : MaterialGraph::Definitions())
        {
            if (!allowed(definition.Kind))
            {
                continue;
            }
            const char* name = GraphVisuals::Category(definition.Kind).Name;
            if (std::none_of(categories.begin(), categories.end(), [&](const char* c) { return strcmp(c, name) == 0; }))
            {
                categories.push_back(name);
            }
        }
        EditorMenus::Section("すべてのノード");
        for (const char* category : categories)
        {
            // カテゴリの色（UE のノードの見出しの色）をアイコンに付ける
            ImU32 categoryColor = 0;
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (allowed(definition.Kind) && strcmp(GraphVisuals::Category(definition.Kind).Name, category) == 0)
                {
                    categoryColor = GraphVisuals::Category(definition.Kind).Color;
                    break;
                }
            }
            if (!EditorMenus::Menu(VectorIcons::Icon::Node, category, true, categoryColor))
            {
                continue;
            }
            for (const auto& definition : MaterialGraph::Definitions())
            {
                if (allowed(definition.Kind) && strcmp(GraphVisuals::Category(definition.Kind).Name, category) == 0 &&
                    EditorMenus::MenuItem(VectorIcons::Icon::Node, definition.Name, nullptr, false, true,
                                          categoryColor))
                {
                    chosen = definition.Kind;
                    ImGui::EndMenu();
                    return true;
                }
            }
            ImGui::EndMenu();
        }
        return false;
    }

    // ============================================================ パネルの開閉
    // たたんだパネルの代わりに置く細い帯。クリックで開く。戻り値：開くよう押された
    inline bool CollapsedPanelStrip(const char* id, const char* label, float height)
    {
        ImGui::PushID(id);
        const bool pressed = ImGui::Button(label, ImVec2(ImGui::GetFrameHeight(), (std::max)(height, 1.0f)));
        ImGui::PopID();
        return pressed;
    }
}
