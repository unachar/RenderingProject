#pragma once
// エディターのデザインシステム。色は現在の ImGui テーマから導き、余白・角丸・部品の作り方をここで決める。
// ImGui だけに依存する（エンジンと、Vulkan の検証ツールで同じ見た目になる）
#include "editorvectoricons.h"
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace EditorDesign
{
    // ---- 余白は 4px の倍数、角丸は 3 段階。UI スケールは文字の大きさに連動させる
    inline float Unit() { return ImGui::GetFontSize() * 0.25f; }
    inline float Space(float steps) { return std::floor(Unit() * steps); }
    inline constexpr float kRadiusSmall = 2.0f, kRadius = 3.0f, kRadiusLarge = 5.0f;

    // ---- 意味を持つ色。装飾には使わない
    inline constexpr ImU32 kInfo = IM_COL32(112, 162, 214, 255);
    inline constexpr ImU32 kSuccess = IM_COL32(116, 178, 110, 255);
    inline constexpr ImU32 kWarning = IM_COL32(222, 170, 74, 255);
    inline constexpr ImU32 kError = IM_COL32(222, 96, 84, 255);

    inline ImU32 WithAlpha(ImU32 color, float alpha)
    {
        return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f) << IM_COL32_A_SHIFT);
    }
    inline ImU32 Mix(ImU32 a, ImU32 b, float t)
    {
        const ImVec4 x = ImGui::ColorConvertU32ToFloat4(a), y = ImGui::ColorConvertU32ToFloat4(b);
        return ImGui::ColorConvertFloat4ToU32(ImLerp(x, y, t));
    }
    inline ImU32 Text(float alpha = 1.0f) { return ImGui::GetColorU32(ImGuiCol_Text, alpha); }
    inline ImU32 Muted() { return ImGui::GetColorU32(ImGuiCol_TextDisabled); }
    inline ImU32 Accent() { return ImGui::GetColorU32(ImGuiCol_CheckMark); }
    inline ImU32 Panel() { return ImGui::GetColorU32(ImGuiCol_WindowBg); }
    inline ImU32 Line() { return ImGui::GetColorU32(ImGuiCol_Separator); }
    inline bool DarkTheme()
    {
        const ImVec4 c = ImGui::GetStyleColorVec4(ImGuiCol_WindowBg);
        return c.x + c.y + c.z < 1.5f;
    }
    // 面の重なり。level が大きいほど手前（暗いテーマでは明るく、明るいテーマでは暗く）
    inline ImU32 Surface(int level)
    {
        const ImU32 toward = DarkTheme() ? IM_COL32_WHITE : IM_COL32_BLACK;
        return WithAlpha(Mix(Panel(), toward, 0.035f * static_cast<float>(level)), 1.0f);
    }

    // アイコン付きのボタン。text が空なら正方形。pressed は「選択中」の見た目
    inline bool Button(const char* id, VectorIcons::Icon icon, const char* text = nullptr, const char* tooltip = nullptr, bool pressed = false, bool enabled = true, ImU32 iconColor = 0)
    {
        const bool hasText = text && text[0];
        const float h = ImGui::GetFrameHeight(), size = ImGui::GetFontSize(), pad = std::floor((h - size) * 0.5f) + 1.0f;
        const float width = hasText ? pad * 2 + size + Space(1) + ImGui::CalcTextSize(text).x + Space(1) : h;
        ImGui::BeginDisabled(!enabled);
        const ImVec2 min = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, h));
        const ImVec2 max(min.x + width, min.y + h);
        const bool hovered = ImGui::IsItemHovered(), active = ImGui::IsItemActive();
        ImDrawList* draw = ImGui::GetWindowDrawList();
        if (pressed || active) // オンの状態は面を一段浮かせ、アイコンだけをアクセント色にする（塗りつぶしは主操作だけ）
            draw->AddRectFilled(min, max, ImGui::GetColorU32(hovered ? ImGuiCol_ButtonHovered : ImGuiCol_Button), kRadius);
        else if (hovered)
            draw->AddRectFilled(min, max, ImGui::GetColorU32(ImGuiCol_ButtonHovered), kRadius);
        ImGui::RenderNavCursor(ImRect(min, max), ImGui::GetItemID());
        const ImU32 color = ImGui::GetColorU32(ImGuiCol_Text);
        VectorIcons::Draw(draw, ImVec2(min.x + (hasText ? pad : (h - size) * 0.5f), min.y + (h - size) * 0.5f), size, icon, enabled && iconColor ? iconColor : (pressed && enabled ? Accent() : color));
        if (hasText)
            draw->AddText(ImVec2(min.x + pad + size + Space(1), min.y + (h - ImGui::GetFontSize()) * 0.5f), color, text);
        ImGui::EndDisabled();
        if (tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip | ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("%s", tooltip);
        return clicked;
    }

    // パネル内の見出し。開閉できる
    inline bool Section(const char* label, bool defaultOpen = true)
    {
        ImGui::PushStyleColor(ImGuiCol_Header, Surface(1));
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, Surface(3));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, Surface(3));
        const bool open = ImGui::CollapsingHeader(label, defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0);
        ImGui::PopStyleColor(3);
        return open;
    }

    // 「ラベル左・値右」の行。次に置く入力欄の幅まで決める
    inline void PropertyLabel(const char* label, const char* tooltip = nullptr, float fraction = 0.4f)
    {
        const float full = ImGui::GetContentRegionAvail().x, width = std::clamp(full * fraction, Space(12), Space(48));
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::AlignTextToFramePadding();
        const float y = ImGui::GetCursorScreenPos().y + ImGui::GetStyle().FramePadding.y;
        ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(p.x, y), ImVec2(p.x + width - Space(1), y + ImGui::GetFontSize()), p.x + width - Space(1), label, nullptr, nullptr);
        ImGui::Dummy(ImVec2(width - Space(1), ImGui::GetFrameHeight()));
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip) && (tooltip || ImGui::CalcTextSize(label).x > width - Space(1)))
            ImGui::SetTooltip("%s", tooltip ? tooltip : label);
        ImGui::SameLine(0, Space(1));
        ImGui::SetNextItemWidth(-FLT_MIN);
    }

    // 検索欄。文字があるときだけ消去ボタンを出す。ctrl+F などからのフォーカスは focus で渡す
    inline bool Search(const char* id, char* buffer, size_t size, const char* hint, float width = -FLT_MIN, bool focus = false, ImGuiInputTextFlags flags = 0)
    {
        ImGui::PushID(id);
        const float h = ImGui::GetFrameHeight(), icon = ImGui::GetFontSize();
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(icon + Space(2.5f), ImGui::GetStyle().FramePadding.y));
        if (focus)
            ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(width);
        ImGui::SetNextItemAllowOverlap();
        const bool changed = ImGui::InputTextWithHint("##text", hint, buffer, size, flags);
        ImGui::PopStyleVar();
        const ImVec2 min = ImGui::GetItemRectMin(), max = ImGui::GetItemRectMax();
        VectorIcons::Draw(ImGui::GetWindowDrawList(), ImVec2(min.x + Space(1), min.y + (h - icon) * 0.5f), icon, VectorIcons::Icon::Search, Muted());
        bool cleared = false;
        if (buffer[0] && ImGui::IsMouseHoveringRect(ImVec2(max.x - h, min.y), max))
        {
            ImGui::GetWindowDrawList()->AddText(ImVec2(max.x - h * 0.7f, min.y + (h - icon) * 0.5f), Text(), "×");
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                buffer[0] = '\0', cleared = true;
        }
        ImGui::PopID();
        return changed || cleared;
    }

    // 2〜5 個の排他的な切り替え
    inline bool Segmented(const char* id, int& value, const char* const* labels, int count)
    {
        ImGui::PushID(id);
        bool changed = false;
        const float pad = Space(2), h = ImGui::GetFrameHeight();
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        float width = 0;
        for (int i = 0; i < count; ++i)
            width += ImGui::CalcTextSize(labels[i]).x + pad * 2;
        ImDrawList* draw = ImGui::GetWindowDrawList();
        draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + h), ImGui::GetColorU32(ImGuiCol_FrameBg), kRadius);
        float x = origin.x;
        for (int i = 0; i < count; ++i)
        {
            const float w = ImGui::CalcTextSize(labels[i]).x + pad * 2;
            ImGui::SetCursorScreenPos(ImVec2(x, origin.y));
            ImGui::PushID(i);
            if (ImGui::InvisibleButton("##segment", ImVec2(w, h)) && value != i)
                value = i, changed = true;
            const bool hovered = ImGui::IsItemHovered();
            ImGui::PopID();
            if (value == i)
                {
                draw->AddRectFilled(ImVec2(x + 1, origin.y + 1), ImVec2(x + w - 1, origin.y + h - 1), ImGui::GetColorU32(ImGuiCol_Button), kRadius);
                draw->AddRectFilled(ImVec2(x + pad, origin.y + h - 3), ImVec2(x + w - pad, origin.y + h - 1), Accent(), 1);
            }
            draw->AddText(ImVec2(x + pad, origin.y + (h - ImGui::GetFontSize()) * 0.5f), value == i || hovered ? Text() : Muted(), labels[i]);
            x += w;
        }
        ImGui::PopID();
        return changed;
    }

    // 短い状態表示（件数・型・CPU / GPU など）
    inline void Badge(const char* text, ImU32 color)
    {
        const ImVec2 size = ImGui::CalcTextSize(text), min = ImGui::GetCursorScreenPos();
        const float pad = Space(1);
        ImGui::Dummy(ImVec2(size.x + pad * 2, size.y));
        ImGui::GetWindowDrawList()->AddRectFilled(min, ImVec2(min.x + size.x + pad * 2, min.y + size.y), WithAlpha(color, 0.18f), kRadius);
        ImGui::GetWindowDrawList()->AddText(ImVec2(min.x + pad, min.y), color, text);
    }

    // 何も無いときの案内。次にすることを 1 つ示す
    inline void EmptyState(VectorIcons::Icon icon, const char* title, const char* hint)
    {
        const ImVec2 area = ImGui::GetContentRegionAvail(), origin = ImGui::GetCursorScreenPos();
        const float size = ImGui::GetFontSize() * 2, wrap = (std::min)(area.x - Space(8), Space(80));
        const ImVec2 t = ImGui::CalcTextSize(title), h = ImGui::CalcTextSize(hint, nullptr, false, wrap);
        float y = origin.y + (std::max)((area.y - size - t.y - h.y - Space(4)) * 0.45f, Space(2));
        ImDrawList* draw = ImGui::GetWindowDrawList();
        VectorIcons::Draw(draw, ImVec2(origin.x + (area.x - size) * 0.5f, y), size, icon, WithAlpha(Muted(), 0.7f));
        y += size + Space(2);
        draw->AddText(ImVec2(origin.x + (area.x - t.x) * 0.5f, y), Text(), title);
        draw->AddText(nullptr, 0, ImVec2(origin.x + (area.x - h.x) * 0.5f, y + t.y + Space(1)), Muted(), hint, nullptr, wrap);
    }
}
