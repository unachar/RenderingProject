#pragma once
#include "editorvectoricons.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <string>

// ============================================================================
// EditorMenus：Unreal Engine 5 と同じ見た目の右クリックメニューの部品
//  ・Section：「CREATE BASIC ASSET ────」のような小さな見出しと区切り線
//  ・Item / Menu：左に単色アイコンを置いたメニュー項目 / サブメニュー
//  ・LargeItem：大きなアイコンの下に種類の色の帯を付けた項目（UE の基本アセット作成）
//  ImGui の MenuItem / BeginMenu をそのまま使うので、キーボード操作・無効表示・ショートカット表示は標準のまま
// ============================================================================
namespace EditorMenus
{
    // メニュー項目のアイコンの大きさ（文字の高さに合わせる）
    inline float IconSize()
    {
        return ImGui::GetTextLineHeight();
    }

    // アイコンの場所を空けるための空白（ImGui の icon 欄に渡す。幅が IconSize 以上になるまで並べる）
    inline const char* IconSpace()
    {
        static std::string spaces;
        static float cachedFontSize = 0.0f;
        if (cachedFontSize != ImGui::GetFontSize())
        {
            cachedFontSize = ImGui::GetFontSize();
            spaces = " ";
            while (ImGui::CalcTextSize(spaces.c_str()).x < IconSize() + 2.0f && spaces.size() < 16)
            {
                spaces += " ";
            }
        }
        return spaces.c_str();
    }

    inline ImU32 IconColor(ImU32 color, bool enabled)
    {
        ImVec4 value = color != 0 ? ImGui::ColorConvertU32ToFloat4(color) : ImGui::GetStyleColorVec4(ImGuiCol_Text);
        value.w *= ImGui::GetStyle().Alpha * (enabled ? 1.0f : ImGui::GetStyle().DisabledAlpha);
        return ImGui::ColorConvertFloat4ToU32(value);
    }

    // 項目の左端（rowMin）にアイコンを描く。baseOffset は項目を描く前の CurrLineTextBaseOffset
    inline void DrawItemIcon(ImDrawList* draw, ImVec2 rowMin, float baseOffset, VectorIcons::Icon icon, ImU32 color,
                             bool enabled)
    {
        const float size = IconSize() * 0.9f;
        const ImVec2 min(rowMin.x + 1.0f, rowMin.y + baseOffset + (ImGui::GetTextLineHeight() - size) * 0.5f);
        VectorIcons::Draw(draw, min, size, icon, IconColor(color, enabled));
    }

    // 「FOLDER ────────」の見出し。UE と同じく小さめの灰色の文字に、右端まで細い線を引く
    inline void Section(const char* label)
    {
        ImGui::Spacing();
        const float fontSize = ImGui::GetFontSize() * 0.82f;
        const ImVec2 position = ImGui::GetCursorScreenPos();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImU32 color = ImGui::GetColorU32(ImGuiCol_TextDisabled);
        draw->AddText(ImGui::GetFont(), fontSize, position, color, label);
        const float textWidth = ImGui::GetFont()->CalcTextSizeA(fontSize, FLT_MAX, 0.0f, label).x;
        const float right = ImGui::GetWindowPos().x + ImGui::GetWindowWidth() - ImGui::GetStyle().WindowPadding.x;
        const float lineY = position.y + fontSize * 0.55f;
        if (right > position.x + textWidth + 12.0f)
        {
            draw->AddLine(ImVec2(position.x + textWidth + 8.0f, lineY), ImVec2(right, lineY),
                          ImGui::GetColorU32(ImGuiCol_Separator));
        }
        // 見出しだけでメニューの幅が決まるよう、文字 + 線の最小幅を確保する
        ImGui::Dummy(ImVec2(textWidth + 40.0f, fontSize + 2.0f));
    }

    // アイコン付きのメニュー項目。color が 0 なら文字と同じ色
    inline bool Item(VectorIcons::Icon icon, const char* label, const char* shortcut = nullptr, bool enabled = true,
                     ImU32 color = 0, bool selected = false)
    {
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const ImVec2 rowMin = window->DC.CursorPos;
        const float baseOffset = window->DC.CurrLineTextBaseOffset;
        const bool pressed = ImGui::MenuItemEx(label, IconSpace(), shortcut, selected, enabled);
        DrawItemIcon(window->DrawList, rowMin, baseOffset, icon, color, enabled);
        return pressed;
    }

    // ImGui::MenuItem と同じ引数の並び（label, shortcut, selected, enabled）にアイコンを足したもの。
    // 既存の ImGui::MenuItem 呼び出しを、引数を並べ替えずにアイコン付きへ置き換えるときに使う
    inline bool MenuItem(VectorIcons::Icon icon, const char* label, const char* shortcut = nullptr, bool selected = false,
                         bool enabled = true, ImU32 color = 0)
    {
        return Item(icon, label, shortcut, enabled, color, selected);
    }

    // アイコン付きのサブメニュー（開いたら EndMenu を呼ぶ）
    inline bool Menu(VectorIcons::Icon icon, const char* label, bool enabled = true, ImU32 color = 0)
    {
        // 開くと現在のウィンドウが子メニューに変わるので、親メニューのウィンドウを先に覚えておく
        ImGuiWindow* window = ImGui::GetCurrentWindow();
        const ImVec2 rowMin = window->DC.CursorPos;
        const float baseOffset = window->DC.CurrLineTextBaseOffset;
        const bool open = ImGui::BeginMenuEx(label, IconSpace(), enabled);
        DrawItemIcon(window->DrawList, rowMin, baseOffset, icon, color, enabled);
        return open;
    }

    // ============================================================ 大きな右クリックメニュー
    // クリックした点をメニューの左下にして上へ伸ばす（下側の項目がマウスから遠くならないように）。
    // 文字・アイコン・余白は scale 倍。BeginLargePopupContext* が true のときは EndLargePopup で閉じる。

    // 開いているポップアップを、開いた点が左下に来る位置へ置く（画面からはみ出す分は内側へ寄せる）
    inline void PlacePopupAboveClick(const char* strId)
    {
        const ImGuiContext& context = *ImGui::GetCurrentContext();
        const ImGuiID id = ImGui::GetID(strId);
        for (const ImGuiPopupData& popup : context.OpenPopupStack)
        {
            if (popup.PopupId != id)
            {
                continue;
            }
            // 最初のフレームは大きさが分からない（ImGui はそのフレームを表示しない）ので、前のフレームの大きさを使う
            const ImVec2 size = popup.Window ? popup.Window->Size : ImVec2(0.0f, 0.0f);
            const ImGuiViewport* viewport = ImGui::GetWindowViewport();
            const ImVec2 areaMin = viewport->WorkPos;
            const ImVec2 areaMax(viewport->WorkPos.x + viewport->WorkSize.x, viewport->WorkPos.y + viewport->WorkSize.y);
            ImVec2 position(popup.OpenMousePos.x, popup.OpenMousePos.y - size.y);
            position.x = (std::max)(areaMin.x, (std::min)(position.x, areaMax.x - size.x));
            position.y = (std::max)(areaMin.y, (std::min)(position.y, areaMax.y - size.y));
            ImGui::SetNextWindowPos(position, ImGuiCond_Always);
            return;
        }
    }

    inline void PushLargePopupStyle(float scale)
    {
        const ImGuiStyle& style = ImGui::GetStyle();
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(style.WindowPadding.x * scale, style.WindowPadding.y * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(style.FramePadding.x * scale, style.FramePadding.y * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(style.ItemSpacing.x * scale, style.ItemSpacing.y * scale));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, style.PopupRounding * scale);
        ImGui::PushFont(nullptr, ImGui::GetFontSize() * scale);
    }

    inline void PopLargePopupStyle()
    {
        ImGui::PopFont();
        ImGui::PopStyleVar(4);
    }

    inline bool BeginLargePopupContextItem(const char* strId, float scale)
    {
        PlacePopupAboveClick(strId);
        PushLargePopupStyle(scale);
        if (ImGui::BeginPopupContextItem(strId))
        {
            return true;
        }
        PopLargePopupStyle();
        return false;
    }

    inline bool BeginLargePopupContextWindow(const char* strId, ImGuiPopupFlags flags, float scale)
    {
        PlacePopupAboveClick(strId);
        PushLargePopupStyle(scale);
        if (ImGui::BeginPopupContextWindow(strId, flags))
        {
            return true;
        }
        PopLargePopupStyle();
        return false;
    }

    inline void EndLargePopup()
    {
        ImGui::EndPopup();
        PopLargePopupStyle();
    }

    // UE の「基本アセットを作成」の項目：暗いタイルに大きなアイコン、その下に種類の色の帯、右に名前
    inline bool LargeItem(const char* id, VectorIcons::Icon icon, ImU32 typeColor, const char* label,
                          const char* tooltip = nullptr)
    {
        const float lineHeight = ImGui::GetTextLineHeight();
        const float tile = lineHeight * 2.1f;
        const float height = tile + 4.0f;
        const float labelWidth = ImGui::CalcTextSize(label).x;
        ImGui::PushID(id);
        const bool pressed = ImGui::Selectable("##LargeMenuItem", false, ImGuiSelectableFlags_SpanAvailWidth,
                                               ImVec2(tile + 10.0f + labelWidth + 24.0f, height));
        ImGui::PopID();
        const ImVec2 min = ImGui::GetItemRectMin();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        const ImVec2 tileMin(min.x + 2.0f, min.y + 2.0f);
        const ImVec2 tileMax(tileMin.x + tile, tileMin.y + tile);
        draw->AddRectFilled(tileMin, tileMax, IM_COL32(22, 22, 24, 255), 2.0f);
        const float iconSize = tile * 0.62f;
        VectorIcons::Draw(draw, ImVec2(tileMin.x + (tile - iconSize) * 0.5f, tileMin.y + (tile - iconSize) * 0.42f),
                          iconSize, icon, VectorIcons::Shade(typeColor, 1.15f));
        // 種類の色の帯（UE のアセット色）
        draw->AddRectFilled(ImVec2(tileMin.x, tileMax.y - 3.0f), tileMax, typeColor, 2.0f, ImDrawFlags_RoundCornersBottom);
        draw->AddText(ImVec2(tileMax.x + 10.0f, min.y + (height - lineHeight) * 0.5f), ImGui::GetColorU32(ImGuiCol_Text),
                      label);
        if (tooltip && tooltip[0] != '\0')
        {
            ImGui::SetItemTooltip("%s", tooltip);
        }
        return pressed;
    }
} // namespace EditorMenus
